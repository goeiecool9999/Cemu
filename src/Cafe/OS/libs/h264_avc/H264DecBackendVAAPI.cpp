#include "H264DecBackendVAAPI.h"

#if BOOST_OS_LINUX || BOOST_OS_BSD
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#elif BOOST_OS_MACOS
#include <dlfcn.h>
#endif

namespace H264
{
	bool H264_IsBotW();

	using namespace VA;

	namespace
	{
		constexpr uint32 kMaxReorderDepth = 4; // H264DECExecute can only hide the latency of a few frames
		constexpr uint32 kMaxRefFrames = 16;
		constexpr uint32 kSurfaceSlack = 2;

		void* OpenLibrary(const char* name)
		{
#if BOOST_OS_WINDOWS
			return (void*)LoadLibraryA(name);
#else
			return dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
		}

		void* GetLibrarySymbol(void* library, const char* name)
		{
#if BOOST_OS_WINDOWS
			return (void*)GetProcAddress((HMODULE)library, name);
#else
			return dlsym(library, name);
#endif
		}

		void LogVAMessage(const char* message, LogType type)
		{
			std::string_view msg(message);
			while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r'))
				msg.remove_suffix(1);
			cemuLog_log(type, "VAAPI: {}", msg);
		}

		void VAErrorCallback(void* userContext, const char* message)
		{
			LogVAMessage(message, LogType::Force);
		}

		void VAInfoCallback(void* userContext, const char* message)
		{
			LogVAMessage(message, LogType::H264);
		}

		// libva is only loaded once and never unloaded
		const LibVAFunctions* GetLibVA()
		{
			static LibVAFunctions functions{};
			static const bool isLoaded = []() {
#if BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_OS_WINDOWS
#if BOOST_OS_WINDOWS
				const char* vaLibName = "libva.dll";
				const char* platformLibName = "libva_win32.dll";
#else
				const char* vaLibName = "libva.so.2";
				const char* platformLibName = "libva-drm.so.2";
#endif
				void* vaLib = OpenLibrary(vaLibName);
				void* platformLib = vaLib ? OpenLibrary(platformLibName) : nullptr;
				if (!vaLib || !platformLib)
				{
					cemuLog_log(LogType::H264, "H264 VAAPI: {} is not available", vaLib ? platformLibName : vaLibName);
					return false;
				}
				bool hasAll = true;
				auto load = [&hasAll](void* lib, auto& target, const char* name, bool isOptional = false) {
					target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(GetLibrarySymbol(lib, name));
					if (!target && !isOptional)
					{
						cemuLog_log(LogType::H264, "H264 VAAPI: Missing function {}", name);
						hasAll = false;
					}
				};
#define LOAD_VA(name) load(vaLib, functions.name, #name)
				LOAD_VA(vaInitialize);
				LOAD_VA(vaTerminate);
				LOAD_VA(vaErrorStr);
				LOAD_VA(vaMaxNumEntrypoints);
				LOAD_VA(vaQueryConfigEntrypoints);
				LOAD_VA(vaGetConfigAttributes);
				LOAD_VA(vaCreateConfig);
				LOAD_VA(vaDestroyConfig);
				LOAD_VA(vaCreateSurfaces);
				LOAD_VA(vaDestroySurfaces);
				LOAD_VA(vaCreateContext);
				LOAD_VA(vaDestroyContext);
				LOAD_VA(vaCreateBuffer);
				LOAD_VA(vaDestroyBuffer);
				LOAD_VA(vaMapBuffer);
				LOAD_VA(vaUnmapBuffer);
				LOAD_VA(vaBeginPicture);
				LOAD_VA(vaRenderPicture);
				LOAD_VA(vaEndPicture);
				LOAD_VA(vaSyncSurface);
				LOAD_VA(vaMaxNumImageFormats);
				LOAD_VA(vaQueryImageFormats);
				LOAD_VA(vaCreateImage);
				LOAD_VA(vaDestroyImage);
				LOAD_VA(vaGetImage);
#undef LOAD_VA
				load(vaLib, functions.vaSetErrorCallback, "vaSetErrorCallback", true);
				load(vaLib, functions.vaSetInfoCallback, "vaSetInfoCallback", true);
#if BOOST_OS_WINDOWS
				load(platformLib, functions.vaGetDisplayWin32, "vaGetDisplayWin32");
#else
				load(platformLib, functions.vaGetDisplayDRM, "vaGetDisplayDRM");
#endif
				return hasAll;
#else
				// libva is not available on this platform (macOS)
				return false;
#endif
			}();
			return isLoaded ? &functions : nullptr;
		}

		constexpr VAProfile kSupportedProfiles[] = {VAProfileH264High, VAProfileH264Main, VAProfileH264ConstrainedBaseline};

		bool IsProfileSupported(const LibVAFunctions& va, VADisplay display, VAProfile profile)
		{
			int maxEntrypoints = va.vaMaxNumEntrypoints(display);
			if (maxEntrypoints <= 0)
				return false;
			std::vector<VAEntrypoint> entrypoints(maxEntrypoints);
			int numEntrypoints = 0;
			if (va.vaQueryConfigEntrypoints(display, profile, entrypoints.data(), &numEntrypoints) != VA_STATUS_SUCCESS)
				return false;
			for (int i = 0; i < numEntrypoints; i++)
			{
				if (entrypoints[i] == VAEntrypointVLD)
					return true;
			}
			return false;
		}

		bool InitializeDisplay(const LibVAFunctions& va, VADisplay display)
		{
			if (!display)
				return false;
			if (va.vaSetErrorCallback)
				va.vaSetErrorCallback(display, VAErrorCallback, nullptr);
			if (va.vaSetInfoCallback)
				va.vaSetInfoCallback(display, VAInfoCallback, nullptr);
			int major = 0, minor = 0;
			bool isUsable = va.vaInitialize(display, &major, &minor) == VA_STATUS_SUCCESS;
			if (isUsable)
			{
				isUsable = false;
				for (VAProfile profile : kSupportedProfiles)
					isUsable |= IsProfileSupported(va, display, profile);
			}
			if (!isUsable)
				va.vaTerminate(display); // also releases the display if initialization failed
			return isUsable;
		}

		struct DisplayHandle
		{
			VADisplay display{nullptr};
			int drmFd{-1};
		};

		DisplayHandle CreateDisplay(const LibVAFunctions& va)
		{
			DisplayHandle handle;
#if BOOST_OS_WINDOWS
			// default adapter
			VADisplay display = va.vaGetDisplayWin32(nullptr);
			if (InitializeDisplay(va, display))
				handle.display = display;
#elif BOOST_OS_LINUX || BOOST_OS_BSD
			// open the first render node that supports H264 decoding
			for (int i = 128; i < 192; i++)
			{
				std::string path = fmt::format("/dev/dri/renderD{}", i);
				int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
				if (fd < 0)
					continue;
				VADisplay display = va.vaGetDisplayDRM(fd);
				if (InitializeDisplay(va, display))
				{
					cemuLog_log(LogType::H264, "H264 VAAPI: Using {}", path);
					handle.display = display;
					handle.drmFd = fd;
					break;
				}
				close(fd);
			}
#endif
			return handle;
		}

		const char* GetErrorString(const LibVAFunctions& va, VAStatus status)
		{
			const char* str = va.vaErrorStr(status);
			return str ? str : "unknown error";
		}

		// zig-zag scan order -> raster order
		constexpr uint8 kZigZag4x4[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
		constexpr uint8 kZigZag8x8[64] = {
			0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
			12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
			35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
			58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

		uint8 GetVASliceType(const H264SliceType& sliceType)
		{
			if (sliceType.isSliceTypeP())
				return 0;
			if (sliceType.isSliceTypeB())
				return 1;
			if (sliceType.isSliceTypeI())
				return 2;
			if (sliceType.isSliceTypeSP())
				return 3;
			return 4;
		}
	} // namespace

	H264DecBackendVAAPI::~H264DecBackendVAAPI()
	{
		StopDecoderThread();
		DestroyDecodeResources();
		CloseDisplay();
	}

	bool H264DecBackendVAAPI::IsAvailable()
	{
		static const bool isAvailable = []() {
			const LibVAFunctions* va = GetLibVA();
			if (!va)
				return false;
			DisplayHandle handle = CreateDisplay(*va);
			if (!handle.display)
			{
				cemuLog_log(LogType::H264, "H264 VAAPI: No usable VA display with H264 decode support found");
				return false;
			}
			va->vaTerminate(handle.display);
#if BOOST_OS_LINUX || BOOST_OS_BSD
			close(handle.drmFd);
#endif
			return true;
		}();
		return isAvailable;
	}

	bool H264DecBackendVAAPI::OpenDisplay()
	{
		const LibVAFunctions* va = GetLibVA();
		if (!va)
			return false;
		DisplayHandle handle = CreateDisplay(*va);
		m_display = handle.display;
		m_drmFd = handle.drmFd;
		return m_display != nullptr;
	}

	void H264DecBackendVAAPI::CloseDisplay()
	{
		if (m_display)
			GetLibVA()->vaTerminate(m_display);
		m_display = nullptr;
#if BOOST_OS_LINUX || BOOST_OS_BSD
		if (m_drmFd >= 0)
			close(m_drmFd);
#endif
		m_drmFd = -1;
	}

	void H264DecBackendVAAPI::Init(bool isBufferedMode)
	{
		m_isBufferedMode = isBufferedMode;
		if (!m_display && !OpenDisplay())
			cemuLog_log(LogType::Force, "H264: Failed to open VAAPI display. Video playback will not work");
		m_parserState = {};
		m_parserOutput = std::make_unique<h264ParserOutput_t>();
	}

	VAProfile H264DecBackendVAAPI::SelectProfile(uint8 profileIdc) const
	{
		const LibVAFunctions& va = *GetLibVA();
		// most specific profile first, High is a superset of the others
		std::vector<VAProfile> candidates;
		if (profileIdc == 66)
			candidates = {VAProfileH264ConstrainedBaseline, VAProfileH264Main, VAProfileH264High};
		else if (profileIdc == 77 || profileIdc == 88)
			candidates = {VAProfileH264Main, VAProfileH264High};
		else
			candidates = {VAProfileH264High, VAProfileH264Main};
		for (VAProfile profile : candidates)
		{
			if (IsProfileSupported(va, m_display, profile))
				return profile;
		}
		return VAProfileNone;
	}

	bool H264DecBackendVAAPI::CreateDecodeResources(const StreamConfig& config)
	{
		const LibVAFunctions& va = *GetLibVA();
		auto check = [&](VAStatus status, const char* what) {
			if (status == VA_STATUS_SUCCESS)
				return true;
			cemuLog_log(LogType::Force, "H264 VAAPI: {} failed: {}", what, GetErrorString(va, status));
			DestroyDecodeResources();
			return false;
		};

		VAConfigAttrib attrib{VAConfigAttribRTFormat, 0};
		if (!check(va.vaGetConfigAttributes(m_display, config.profile, VAEntrypointVLD, &attrib, 1), "vaGetConfigAttributes"))
			return false;
		if (!(attrib.value & VA_RT_FORMAT_YUV420))
		{
			cemuLog_log(LogType::Force, "H264 VAAPI: Driver does not support YUV420 surfaces");
			return false;
		}
		attrib.value = VA_RT_FORMAT_YUV420;
		if (!check(va.vaCreateConfig(m_display, config.profile, VAEntrypointVLD, &attrib, 1, &m_config), "vaCreateConfig"))
			return false;

		m_surfaces.assign(config.numSurfaces, VA_INVALID_SURFACE);
		if (!check(va.vaCreateSurfaces(m_display, VA_RT_FORMAT_YUV420, config.width, config.height, m_surfaces.data(), config.numSurfaces, nullptr, 0), "vaCreateSurfaces"))
			return false;
		if (!check(va.vaCreateContext(m_display, m_config, config.width, config.height, VA_PROGRESSIVE, m_surfaces.data(), config.numSurfaces, &m_context), "vaCreateContext"))
			return false;

		// images are used to read back decoded surfaces
		std::vector<VAImageFormat> formats(std::max(va.vaMaxNumImageFormats(m_display), 0));
		int numFormats = 0;
		if (!formats.empty() && !check(va.vaQueryImageFormats(m_display, formats.data(), &numFormats), "vaQueryImageFormats"))
			return false;
		VAImageFormat* nv12 = nullptr;
		for (int i = 0; i < numFormats; i++)
		{
			if (formats[i].fourcc == VA_FOURCC_NV12)
				nv12 = &formats[i];
		}
		if (!nv12)
		{
			cemuLog_log(LogType::Force, "H264 VAAPI: Driver does not support NV12 images");
			DestroyDecodeResources();
			return false;
		}
		if (!check(va.vaCreateImage(m_display, nv12, config.width, config.height, &m_image), "vaCreateImage"))
			return false;
		m_hasImage = true;
		if (m_image.num_planes < 2)
		{
			cemuLog_log(LogType::Force, "H264 VAAPI: Unexpected NV12 image layout");
			DestroyDecodeResources();
			return false;
		}

		m_freeSurfaces.clear();
		for (uint32 i = 0; i < config.numSurfaces; i++)
			m_freeSurfaces.push_back(config.numSurfaces - 1 - i);
		m_dpb.clear();
		m_activeConfig = config;
		m_hasDecodeResources = true;
		return true;
	}

	void H264DecBackendVAAPI::DestroyDecodeResources()
	{
		m_dpb.clear();
		m_freeSurfaces.clear();
		m_hasDecodeResources = false;
		m_activeConfig = {};
		if (!m_display)
			return;
		const LibVAFunctions& va = *GetLibVA();
		if (m_hasImage)
			va.vaDestroyImage(m_display, m_image.image_id);
		m_hasImage = false;
		if (m_context != VA_INVALID_ID)
			va.vaDestroyContext(m_display, m_context);
		m_context = VA_INVALID_ID;
		if (!m_surfaces.empty() && m_surfaces[0] != VA_INVALID_SURFACE)
			va.vaDestroySurfaces(m_display, m_surfaces.data(), (int)m_surfaces.size());
		m_surfaces.clear();
		if (m_config != VA_INVALID_ID)
			va.vaDestroyConfig(m_display, m_config);
		m_config = VA_INVALID_ID;
	}

	bool H264DecBackendVAAPI::IsStreamSupported(const h264State_seq_parameter_set_t& sps) const
	{
		// hardware decoders only support 8-bit 4:2:0 and we don't handle interlaced content
		return sps.frame_mbs_only_flag && sps.chroma_format_idc == 1 && !sps.separate_colour_plane_flag && sps.bit_depth_luma_minus8 == 0 && sps.bit_depth_chroma_minus8 == 0;
	}

	H264DecBackendVAAPI::StreamConfig H264DecBackendVAAPI::GetStreamConfig(const h264State_seq_parameter_set_t& sps) const
	{
		StreamConfig config;
		config.width = (sps.pic_width_in_mbs_minus1 + 1) * 16;
		config.height = (sps.pic_height_in_map_units_minus1 + 1) * 16;
		config.numSurfaces = std::clamp<uint32>(sps.num_ref_frames, 1, kMaxRefFrames) + kMaxReorderDepth + 1 + kSurfaceSlack;
		config.profile = SelectProfile(sps.profile_idc);
		return config;
	}

	uint32 H264DecBackendVAAPI::GetReorderDepth(const h264State_seq_parameter_set_t& sps) const
	{
		if (!m_isBufferedMode || sps.pic_order_cnt_type == 2)
			return 0; // output order is identical to decode order
		if (sps.bitstream_restriction_flag)
			return std::min(sps.max_num_reorder_frames, kMaxReorderDepth);
		return std::min(sps.num_ref_frames, kMaxReorderDepth);
	}

	bool H264DecBackendVAAPI::AcquireSurface(uint32& surfaceIndex)
	{
		if (m_freeSurfaces.empty())
		{
			// stream does not respect its DPB limits. Make room by dropping frames
			OutputOneFrame();
			PruneDpb();
		}
		while (m_freeSurfaces.empty() && !m_dpb.empty())
		{
			auto oldest = std::min_element(m_dpb.begin(), m_dpb.end(), [](const DpbFrame& a, const DpbFrame& b) { return a.decodeOrder < b.decodeOrder; });
			if (oldest->needsOutput)
				OutputFrame(*oldest);
			oldest->isShortTermRef = oldest->isLongTermRef = false;
			PruneDpb();
		}
		if (m_freeSurfaces.empty())
			return false;
		surfaceIndex = m_freeSurfaces.back();
		m_freeSurfaces.pop_back();
		return true;
	}

	void H264DecBackendVAAPI::PruneDpb()
	{
		for (auto it = m_dpb.begin(); it != m_dpb.end();)
		{
			if (!it->isReference() && !it->needsOutput)
			{
				m_freeSurfaces.push_back(it->surfaceIndex);
				it = m_dpb.erase(it);
			}
			else
				++it;
		}
	}

	sint32 H264DecBackendVAAPI::GetFrameNumWrap(const DpbFrame& frame, uint32 curFrameNum, uint32 maxFrameNum)
	{
		return frame.frameNum > curFrameNum ? (sint32)frame.frameNum - (sint32)maxFrameNum : (sint32)frame.frameNum;
	}

	VAPictureH264 H264DecBackendVAAPI::MakeVAPicture(const DpbFrame& frame) const
	{
		VAPictureH264 pic{};
		pic.picture_id = m_surfaces[frame.surfaceIndex];
		pic.frame_idx = frame.isLongTermRef ? frame.longTermFrameIdx : frame.frameNum;
		pic.flags = frame.isLongTermRef ? VA_PICTURE_H264_LONG_TERM_REFERENCE : (frame.isShortTermRef ? VA_PICTURE_H264_SHORT_TERM_REFERENCE : 0);
		pic.TopFieldOrderCnt = frame.topPoc;
		pic.BottomFieldOrderCnt = frame.bottomPoc;
		return pic;
	}

	// 8.2.4 - reference picture list construction (frames only)
	void H264DecBackendVAAPI::BuildRefPicLists(const nal_slice_header_t& header, uint32 maxFrameNum, uint32 curFrameNum, sint32 curPoc, VAPictureH264* list0, VAPictureH264* list1) const
	{
		VAPictureH264 invalidPic{};
		invalidPic.picture_id = VA_INVALID_SURFACE;
		invalidPic.flags = VA_PICTURE_H264_INVALID;
		std::fill_n(list0, 32, invalidPic);
		std::fill_n(list1, 32, invalidPic);

		const bool isP = header.slice_type.isSliceTypeP() || header.slice_type.isSliceTypeSP();
		const bool isB = header.slice_type.isSliceTypeB();
		if (!isP && !isB)
			return;

		std::vector<const DpbFrame*> shortTerm, longTerm;
		for (const DpbFrame& frame : m_dpb)
		{
			if (frame.isLongTermRef)
				longTerm.push_back(&frame);
			else if (frame.isShortTermRef)
				shortTerm.push_back(&frame);
		}
		std::sort(longTerm.begin(), longTerm.end(), [](const DpbFrame* a, const DpbFrame* b) { return a->longTermFrameIdx < b->longTermFrameIdx; });

		std::vector<const DpbFrame*> initList[2];
		if (isP)
		{
			std::sort(shortTerm.begin(), shortTerm.end(), [&](const DpbFrame* a, const DpbFrame* b) { return GetFrameNumWrap(*a, curFrameNum, maxFrameNum) > GetFrameNumWrap(*b, curFrameNum, maxFrameNum); });
			initList[0] = shortTerm;
			initList[0].insert(initList[0].end(), longTerm.begin(), longTerm.end());
		}
		else
		{
			std::vector<const DpbFrame*> before, after;
			for (const DpbFrame* frame : shortTerm)
				(frame->poc() < curPoc ? before : after).push_back(frame);
			std::sort(before.begin(), before.end(), [](const DpbFrame* a, const DpbFrame* b) { return a->poc() > b->poc(); });
			std::sort(after.begin(), after.end(), [](const DpbFrame* a, const DpbFrame* b) { return a->poc() < b->poc(); });
			initList[0] = before;
			initList[0].insert(initList[0].end(), after.begin(), after.end());
			initList[0].insert(initList[0].end(), longTerm.begin(), longTerm.end());
			initList[1] = after;
			initList[1].insert(initList[1].end(), before.begin(), before.end());
			initList[1].insert(initList[1].end(), longTerm.begin(), longTerm.end());
			if (initList[1].size() > 1 && initList[0] == initList[1])
				std::swap(initList[1][0], initList[1][1]);
		}

		const uint32 numLists = isB ? 2 : 1;
		for (uint32 listIdx = 0; listIdx < numLists; listIdx++)
		{
			const uint32 numActive = std::min<uint32>((listIdx == 0 ? header.num_ref_idx_l0_active_minus1 : header.num_ref_idx_l1_active_minus1) + 1, 32);
			std::vector<const DpbFrame*> list = initList[listIdx];
			list.resize(numActive + 1, nullptr); // one temporary extra entry during modification (8.2.4.3)

			// 8.2.4.3 - modification
			const auto* mods = listIdx == 0 ? header.pic_list_modification0Array : header.pic_list_modification1Array;
			const sint32 numMods = listIdx == 0 ? header.pic_list_modification0Count : header.pic_list_modification1Count;
			sint32 picNumPred = (sint32)curFrameNum;
			uint32 refIdx = 0;
			for (sint32 i = 0; i < numMods && refIdx < numActive; i++)
			{
				const DpbFrame* target = nullptr;
				if (mods[i].type == 0 || mods[i].type == 1)
				{
					const sint32 absDiffPicNum = (sint32)mods[i].abs_diff_pic_num_minus1 + 1;
					sint32 picNumNoWrap;
					if (mods[i].type == 0)
					{
						picNumNoWrap = picNumPred - absDiffPicNum;
						if (picNumNoWrap < 0)
							picNumNoWrap += (sint32)maxFrameNum;
					}
					else
					{
						picNumNoWrap = picNumPred + absDiffPicNum;
						if (picNumNoWrap >= (sint32)maxFrameNum)
							picNumNoWrap -= (sint32)maxFrameNum;
					}
					picNumPred = picNumNoWrap;
					const sint32 picNum = picNumNoWrap > (sint32)curFrameNum ? picNumNoWrap - (sint32)maxFrameNum : picNumNoWrap;
					for (const DpbFrame* frame : shortTerm)
					{
						if (GetFrameNumWrap(*frame, curFrameNum, maxFrameNum) == picNum)
							target = frame;
					}
				}
				else if (mods[i].type == 2)
				{
					for (const DpbFrame* frame : longTerm)
					{
						if (frame->longTermFrameIdx == mods[i].long_term_pic_num)
							target = frame;
					}
				}
				if (!target)
					continue; // reference is missing
				for (uint32 c = numActive; c > refIdx; c--)
					list[c] = list[c - 1];
				list[refIdx++] = target;
				uint32 nIdx = refIdx;
				for (uint32 c = refIdx; c <= numActive; c++)
				{
					if (list[c] != target)
						list[nIdx++] = list[c];
				}
			}
			list.resize(numActive);

			// entries which could not be filled (broken streams) are replaced by an arbitrary reference, drivers don't like invalid entries
			const DpbFrame* fallback = nullptr;
			for (const DpbFrame* frame : list)
			{
				if (frame)
				{
					fallback = frame;
					break;
				}
			}
			for (const DpbFrame& frame : m_dpb)
			{
				if (!fallback && frame.isReference())
					fallback = &frame;
			}
			VAPictureH264* out = listIdx == 0 ? list0 : list1;
			for (uint32 i = 0; i < numActive; i++)
			{
				const DpbFrame* frame = list[i] ? list[i] : fallback;
				if (frame)
					out[i] = MakeVAPicture(*frame);
			}
		}
	}

	void H264DecBackendVAAPI::UnmarkAllReferences()
	{
		for (DpbFrame& frame : m_dpb)
			frame.isShortTermRef = frame.isLongTermRef = false;
		m_maxLongTermFrameIdxPlus1 = 0;
	}

	// 8.2.5 - decoded reference picture marking
	void H264DecBackendVAAPI::MarkReferences(const nal_slice_header_t& header, const h264State_seq_parameter_set_t& sps, DpbFrame& curFrame)
	{
		const uint32 maxFrameNum = sps.getMaxFrameNum();
		if (header.IdrPicFlag)
		{
			// all references have been removed before decoding the picture
			if (header.long_term_reference_flag)
			{
				curFrame.isLongTermRef = true;
				curFrame.longTermFrameIdx = 0;
				m_maxLongTermFrameIdxPlus1 = 1;
			}
			else
				m_maxLongTermFrameIdxPlus1 = 0;
		}
		else if (!header.adaptive_ref_pic_marking_mode_flag)
		{
			// sliding window
			while (true)
			{
				uint32 numRefs = 0;
				DpbFrame* oldestShortTerm = nullptr;
				for (DpbFrame& frame : m_dpb)
				{
					if (frame.isLongTermRef)
						numRefs++;
					else if (frame.isShortTermRef)
					{
						numRefs++;
						if (!oldestShortTerm || GetFrameNumWrap(frame, curFrame.frameNum, maxFrameNum) < GetFrameNumWrap(*oldestShortTerm, curFrame.frameNum, maxFrameNum))
							oldestShortTerm = &frame;
					}
				}
				if (numRefs < std::max<uint32>(sps.num_ref_frames, 1) || !oldestShortTerm)
					break;
				oldestShortTerm->isShortTermRef = false;
			}
		}
		else
			ApplyMemoryManagementOps(header, maxFrameNum, curFrame);

		if (!curFrame.isLongTermRef)
			curFrame.isShortTermRef = true;
	}

	void H264DecBackendVAAPI::ApplyMemoryManagementOps(const nal_slice_header_t& header, uint32 maxFrameNum, DpbFrame& curFrame)
	{
		auto findShortTerm = [&](uint32 differenceOfPicNumsMinus1) -> DpbFrame* {
			const sint32 picNumX = (sint32)curFrame.frameNum - ((sint32)differenceOfPicNumsMinus1 + 1);
			for (DpbFrame& frame : m_dpb)
			{
				if (frame.isShortTermRef && !frame.isLongTermRef && GetFrameNumWrap(frame, curFrame.frameNum, maxFrameNum) == picNumX)
					return &frame;
			}
			return nullptr;
		};
		auto freeLongTermIdx = [&](uint32 longTermFrameIdx) {
			for (DpbFrame& frame : m_dpb)
			{
				if (frame.isLongTermRef && frame.longTermFrameIdx == longTermFrameIdx)
					frame.isLongTermRef = false;
			}
		};

		for (sint32 i = 0; i < header.memory_management_control_operation_num; i++)
		{
			const auto& op = header.memory_management_control_operation[i];
			switch (op.op)
			{
			case nal_slice_header_t::MEMOP_REMOVE_REF_FROM_SHORT_TERM:
				if (DpbFrame* frame = findShortTerm(op.difference_of_pic_nums_minus1))
					frame->isShortTermRef = false;
				break;
			case nal_slice_header_t::MEMOP_REMOVE_REF_FROM_LONG_TERM:
				freeLongTermIdx(op.long_term_pic_num); // LongTermPicNum equals LongTermFrameIdx for frames
				break;
			case nal_slice_header_t::MEMOP_MAKE_LONG_TERM_REF:
				if (DpbFrame* frame = findShortTerm(op.difference_of_pic_nums_minus1))
				{
					freeLongTermIdx(op.long_term_frame_idx);
					frame->isShortTermRef = false;
					frame->isLongTermRef = true;
					frame->longTermFrameIdx = op.long_term_frame_idx;
				}
				break;
			case nal_slice_header_t::MEMOP_MAX_LONG_TERM_INDEX:
				m_maxLongTermFrameIdxPlus1 = op.max_long_term_frame_idx_plus1;
				for (DpbFrame& frame : m_dpb)
				{
					if (frame.isLongTermRef && frame.longTermFrameIdx >= m_maxLongTermFrameIdxPlus1)
						frame.isLongTermRef = false;
				}
				break;
			case nal_slice_header_t::MEMOP_REMOVE_ALL_REFS:
			{
				// the current picture is treated as if it had frame_num 0 and the lowest POC. Everything decoded before it is output first
				OutputAllPending();
				UnmarkAllReferences();
				const sint32 tempPicOrderCnt = curFrame.poc();
				curFrame.topPoc -= tempPicOrderCnt;
				curFrame.bottomPoc -= tempPicOrderCnt;
				curFrame.frameNum = 0;
				auto& order = m_parserState.picture_order;
				order.prevPicOrderCntMsb = 0;
				order.prevPicOrderCntLsb = (uint32)curFrame.topPoc;
				order.prevFrameNumOffset = 0;
				order.prevFrameNum = 0;
				break;
			}
			case nal_slice_header_t::MEMOP_MAKE_CURRENT_LONG_TERM_REF:
				freeLongTermIdx(op.long_term_frame_idx);
				curFrame.isLongTermRef = true;
				curFrame.longTermFrameIdx = op.long_term_frame_idx;
				break;
			default:
				break;
			}
		}
	}

	uint32 H264DecBackendVAAPI::GetPendingOutputCount() const
	{
		return (uint32)std::count_if(m_dpb.begin(), m_dpb.end(), [](const DpbFrame& frame) { return frame.needsOutput; });
	}

	void H264DecBackendVAAPI::OutputOneFrame()
	{
		DpbFrame* next = nullptr;
		for (DpbFrame& frame : m_dpb)
		{
			if (!frame.needsOutput)
				continue;
			if (!next || frame.poc() < next->poc() || (frame.poc() == next->poc() && frame.decodeOrder < next->decodeOrder))
				next = &frame;
		}
		if (next)
			OutputFrame(*next);
	}

	void H264DecBackendVAAPI::OutputAllPending()
	{
		while (GetPendingOutputCount() > 0)
			OutputOneFrame();
		PruneDpb();
	}

	void H264DecBackendVAAPI::OutputFrame(DpbFrame& frame)
	{
		const LibVAFunctions& va = *GetLibVA();
		frame.needsOutput = false;
		DecodedSlice& slice = m_decodedSliceArray[frame.sliceIndex];
		uint8* imageOut = (uint8*)slice.result.imageOutput;

		const VASurfaceID surface = m_surfaces[frame.surfaceIndex];
		VAStatus status = va.vaSyncSurface(m_display, surface);
		if (status == VA_STATUS_SUCCESS)
			status = va.vaGetImage(m_display, surface, 0, 0, m_activeConfig.width, m_activeConfig.height, m_image.image_id);
		uint8* imageData = nullptr;
		if (status == VA_STATUS_SUCCESS)
			status = va.vaMapBuffer(m_display, m_image.buf, (void**)&imageData);
		if (status == VA_STATUS_SUCCESS)
		{
			const uint32 width = frame.info.frameWidth;
			const uint32 height = frame.info.frameHeight;
			const uint32 outPitch = frame.info.bytesPerRow;
			const uint8* yIn = imageData + m_image.offsets[0];
			const uint8* uvIn = imageData + m_image.offsets[1];
			uint8* yOut = imageOut;
			for (uint32 row = 0; row < height; row++)
			{
				memcpy(yOut, yIn, width);
				yIn += m_image.pitches[0];
				yOut += outPitch;
			}
			uint8* uvOut = imageOut + (size_t)outPitch * height;
			for (uint32 row = 0; row < height / 2; row++)
			{
				memcpy(uvOut, uvIn, width);
				uvIn += m_image.pitches[1];
				uvOut += outPitch;
			}
			va.vaUnmapBuffer(m_display, m_image.buf);
		}
		else
			cemuLog_log(LogType::Force, "H264 VAAPI: Failed to read back decoded frame: {}", GetErrorString(va, status));

		std::unique_lock _l(m_decodeQueueMtx);
		const double timestamp = slice.result.timestamp;
		void* imagePtr = slice.result.imageOutput;
		slice.result = frame.info;
		slice.result.timestamp = timestamp;
		slice.result.imageOutput = imagePtr;
		slice.result.isDecoded = true;
		slice.result.hasFrame = true;
		m_displayQueue.push_back(frame.sliceIndex);
		_l.unlock();
		coreinit::OSSignalEvent(m_displayQueueEvt);
	}

	// every input is expected to produce an output. If decoding is impossible we output a black frame to not stall the caller
	void H264DecBackendVAAPI::EmitEmptyFrame(uint32 sliceIndex)
	{
		DecodedSlice& slice = m_decodedSliceArray[sliceIndex];
		uint32 width = m_hasDecodeResources ? m_activeConfig.width : 0;
		uint32 height = m_hasDecodeResources ? m_activeConfig.height : 0;
		const uint32 pitch = (width + 0xFF) & ~0xFF;
		if (slice.result.imageOutput && width && height)
		{
			uint8* image = (uint8*)slice.result.imageOutput;
			memset(image, 16, (size_t)pitch * height);
			memset(image + (size_t)pitch * height, 128, (size_t)pitch * height / 2);
		}
		std::unique_lock _l(m_decodeQueueMtx);
		slice.result.isDecoded = true;
		slice.result.hasFrame = false;
		slice.result.frameWidth = width;
		slice.result.frameHeight = height;
		slice.result.bytesPerRow = pitch;
		m_displayQueue.push_back(sliceIndex);
		_l.unlock();
		coreinit::OSSignalEvent(m_displayQueueEvt);
	}

	// 7.4.2.1.1 / 7.4.2.2 - scaling lists. Lists are in zig-zag order unless noted
	void H264DecBackendVAAPI::BuildIQMatrix(const h264State_seq_parameter_set_t& sps, const h264State_pic_parameter_set_t& pps, VAIQMatrixBufferH264& iqMatrix)
	{
		uint8 lists4x4[6][16];
		uint8 lists8x8[2][64];

		// fallbackSps is null when using fall-back rule A (defaults), otherwise rule B (SPS lists)
		auto resolve = [](const auto& signaled, uint8* out, const uint8* defaultList, const uint8* fallbackList, size_t size) {
			if (signaled.isPresent && !signaled.UseDefaultScalingMatrix)
			{
				for (size_t i = 0; i < size; i++)
					out[i] = (uint8)signaled.list[i];
			}
			else if (signaled.isPresent || !fallbackList)
				memcpy(out, defaultList, size);
			else
				memcpy(out, fallbackList, size);
		};

		auto resolveAll = [&](const h264_scaling_matrix4x4_t* signaled4x4, const h264_scaling_matrix8x8_t* signaled8x8, const uint8 (*fallback4x4)[16], const uint8 (*fallback8x8)[64], uint8 (*out4x4)[16], uint8 (*out8x8)[64]) {
			for (int i = 0; i < 6; i++)
			{
				const uint8* defaultList = i < 3 ? h264_default_4x4_Intra : h264_default_4x4_Inter;
				// lists 0 and 3 fall back to the default/SPS list, the others to the previous list
				const uint8* fallback = (i == 0 || i == 3) ? (fallback4x4 ? fallback4x4[i] : nullptr) : out4x4[i - 1];
				resolve(signaled4x4[i], out4x4[i], defaultList, fallback, 16);
			}
			for (int i = 0; i < 2; i++)
			{
				const uint8* defaultList = i == 0 ? h264_default_8x8_Intra : h264_default_8x8_Inter;
				resolve(signaled8x8[i], out8x8[i], defaultList, fallback8x8 ? fallback8x8[i] : nullptr, 64);
			}
		};

		uint8 spsLists4x4[6][16];
		uint8 spsLists8x8[2][64];
		if (sps.seq_scaling_matrix_present_flag)
			resolveAll(sps.ScalingList4x4, sps.ScalingList8x8, nullptr, nullptr, spsLists4x4, spsLists8x8);
		else
		{
			memset(spsLists4x4, 16, sizeof(spsLists4x4));
			memset(spsLists8x8, 16, sizeof(spsLists8x8));
		}

		if (pps.pic_scaling_matrix_present_flag)
		{
			if (sps.seq_scaling_matrix_present_flag)
				resolveAll(pps.ScalingList4x4, pps.ScalingList8x8, spsLists4x4, spsLists8x8, lists4x4, lists8x8);
			else
				resolveAll(pps.ScalingList4x4, pps.ScalingList8x8, nullptr, nullptr, lists4x4, lists8x8);
		}
		else
		{
			memcpy(lists4x4, spsLists4x4, sizeof(lists4x4));
			memcpy(lists8x8, spsLists8x8, sizeof(lists8x8));
		}

		// VA-API expects raster order
		for (int i = 0; i < 6; i++)
		{
			for (int j = 0; j < 16; j++)
				iqMatrix.ScalingList4x4[i][kZigZag4x4[j]] = lists4x4[i][j];
		}
		for (int i = 0; i < 2; i++)
		{
			for (int j = 0; j < 64; j++)
				iqMatrix.ScalingList8x8[i][kZigZag8x8[j]] = lists8x8[i][j];
		}
	}

	void H264DecBackendVAAPI::BuildPictureParameters(const h264State_seq_parameter_set_t& sps, const h264State_pic_parameter_set_t& pps, const nal_slice_header_t& header, const VAPictureH264& curPic, VAPictureParameterBufferH264& pp)
	{
		pp = {};
		pp.CurrPic = curPic;
		for (auto& ref : pp.ReferenceFrames)
		{
			ref.picture_id = VA_INVALID_SURFACE;
			ref.flags = VA_PICTURE_H264_INVALID;
		}
		pp.picture_width_in_mbs_minus1 = (uint16)sps.pic_width_in_mbs_minus1;
		pp.picture_height_in_mbs_minus1 = (uint16)sps.pic_height_in_map_units_minus1;
		pp.bit_depth_luma_minus8 = (uint8)sps.bit_depth_luma_minus8;
		pp.bit_depth_chroma_minus8 = (uint8)sps.bit_depth_chroma_minus8;
		pp.num_ref_frames = (uint8)sps.num_ref_frames;
		pp.seq_fields = (sps.chroma_format_idc & 3) << VA_SEQ_CHROMA_FORMAT_IDC_SHIFT;
		pp.seq_fields |= (uint32)(sps.separate_colour_plane_flag & 1) << VA_SEQ_RESIDUAL_COLOUR_TRANSFORM_FLAG_SHIFT;
		pp.seq_fields |= (uint32)(sps.gaps_in_frame_num_value_allowed_flag & 1) << VA_SEQ_GAPS_IN_FRAME_NUM_VALUE_ALLOWED_FLAG_SHIFT;
		pp.seq_fields |= (uint32)(sps.frame_mbs_only_flag & 1) << VA_SEQ_FRAME_MBS_ONLY_FLAG_SHIFT;
		pp.seq_fields |= (uint32)(sps.mb_adaptive_frame_field_flag & 1) << VA_SEQ_MB_ADAPTIVE_FRAME_FIELD_FLAG_SHIFT;
		pp.seq_fields |= (uint32)(sps.direct_8x8_inference_flag & 1) << VA_SEQ_DIRECT_8X8_INFERENCE_FLAG_SHIFT;
		pp.seq_fields |= (uint32)(sps.level_idc >= 31 ? 1 : 0) << VA_SEQ_MIN_LUMA_BI_PRED_SIZE_8X8_SHIFT;
		pp.seq_fields |= (sps.log2_max_frame_num_minus4 & 0xF) << VA_SEQ_LOG2_MAX_FRAME_NUM_MINUS4_SHIFT;
		pp.seq_fields |= (sps.pic_order_cnt_type & 3) << VA_SEQ_PIC_ORDER_CNT_TYPE_SHIFT;
		pp.seq_fields |= (sps.log2_max_pic_order_cnt_lsb_minus4 & 0xF) << VA_SEQ_LOG2_MAX_PIC_ORDER_CNT_LSB_MINUS4_SHIFT;
		pp.pic_init_qp_minus26 = (sint8)pps.pic_init_qp_minus26;
		pp.pic_init_qs_minus26 = (sint8)pps.pic_init_qs_minus26;
		pp.chroma_qp_index_offset = (sint8)pps.chroma_qp_index_offset;
		pp.second_chroma_qp_index_offset = (sint8)(pps.transform_8x8_mode_flag || pps.pic_scaling_matrix_present_flag ? pps.second_chroma_qp_index_offset : pps.chroma_qp_index_offset);
		pp.pic_fields = (uint32)(pps.entropy_coding_mode_flag & 1) << VA_PIC_ENTROPY_CODING_MODE_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.weighted_pred_flag & 1) << VA_PIC_WEIGHTED_PRED_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.weighted_bipred_idc & 3) << VA_PIC_WEIGHTED_BIPRED_IDC_SHIFT;
		pp.pic_fields |= (uint32)(pps.transform_8x8_mode_flag & 1) << VA_PIC_TRANSFORM_8X8_MODE_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(header.field_pic_flag & 1) << VA_PIC_FIELD_PIC_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.constrained_intra_pred_flag & 1) << VA_PIC_CONSTRAINED_INTRA_PRED_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.bottom_field_pic_order_in_frame_present_flag & 1) << VA_PIC_ORDER_PRESENT_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.deblocking_filter_control_present_flag & 1) << VA_PIC_DEBLOCKING_FILTER_CONTROL_PRESENT_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(pps.redundant_pic_cnt_present_flag & 1) << VA_PIC_REDUNDANT_PIC_CNT_PRESENT_FLAG_SHIFT;
		pp.pic_fields |= (uint32)(header.nal_ref_idc != 0 ? 1 : 0) << VA_PIC_REFERENCE_PIC_FLAG_SHIFT;
		pp.frame_num = (uint16)header.frame_num;
	}

	bool H264DecBackendVAAPI::SubmitPicture(VASurfaceID target, const VAPictureParameterBufferH264& pictureParams, const VAIQMatrixBufferH264& iqMatrix, const std::vector<VASliceParameterBufferH264>& sliceParams, const std::vector<std::pair<const uint8*, uint32>>& sliceData)
	{
		const LibVAFunctions& va = *GetLibVA();
		std::vector<VABufferID> pictureBuffers;
		std::vector<VABufferID> sliceBuffers;
		bool success = true;
		auto createBuffer = [&](VABufferType type, uint32 size, const void* data, std::vector<VABufferID>& list) {
			VABufferID id = VA_INVALID_ID;
			VAStatus status = va.vaCreateBuffer(m_display, m_context, type, size, 1, const_cast<void*>(data), &id);
			if (status != VA_STATUS_SUCCESS)
			{
				cemuLog_log(LogType::Force, "H264 VAAPI: vaCreateBuffer failed: {}", GetErrorString(va, status));
				success = false;
				return;
			}
			list.push_back(id);
		};
		auto check = [&](VAStatus status, const char* what) {
			if (status == VA_STATUS_SUCCESS)
				return true;
			cemuLog_log(LogType::Force, "H264 VAAPI: {} failed: {}", what, GetErrorString(va, status));
			success = false;
			return false;
		};

		createBuffer(VAPictureParameterBufferType, sizeof(pictureParams), &pictureParams, pictureBuffers);
		createBuffer(VAIQMatrixBufferType, sizeof(iqMatrix), &iqMatrix, pictureBuffers);
		for (size_t i = 0; i < sliceParams.size(); i++)
		{
			createBuffer(VASliceParameterBufferType, sizeof(VASliceParameterBufferH264), &sliceParams[i], sliceBuffers);
			createBuffer(VASliceDataBufferType, sliceData[i].second, sliceData[i].first, sliceBuffers);
		}

		if (success && check(va.vaBeginPicture(m_display, m_context, target), "vaBeginPicture"))
		{
			check(va.vaRenderPicture(m_display, m_context, pictureBuffers.data(), (int)pictureBuffers.size()), "vaRenderPicture");
			if (success)
				check(va.vaRenderPicture(m_display, m_context, sliceBuffers.data(), (int)sliceBuffers.size()), "vaRenderPicture");
			check(va.vaEndPicture(m_display, m_context), "vaEndPicture");
		}

		for (VABufferID id : pictureBuffers)
			va.vaDestroyBuffer(m_display, id);
		for (VABufferID id : sliceBuffers)
			va.vaDestroyBuffer(m_display, id);
		return success;
	}

	void H264DecBackendVAAPI::Decode(DecodedSlice& decodedSlice)
	{
		const uint32 sliceIndex = (uint32)std::distance(m_decodedSliceArray.data(), &decodedSlice);
		if (!m_display || !m_parserOutput)
		{
			EmitEmptyFrame(sliceIndex);
			return;
		}
		const LibVAFunctions& va = *GetLibVA();

		uint8* inputData = decodedSlice.dataToDecode.m_data;
		h264Parse(&m_parserState, m_parserOutput.get(), inputData, decodedSlice.dataToDecode.m_length, true);
		const h264ParserOutput_t& parsed = *m_parserOutput;
		if (parsed.sliceCount == 0)
		{
			cemuLog_log(LogType::H264, "H264 VAAPI: Input does not contain any slices");
			EmitEmptyFrame(sliceIndex);
			return;
		}
		const h264State_seq_parameter_set_t& sps = m_parserState.sps;
		const h264State_pic_parameter_set_t& pps = m_parserState.pps;
		if (!IsStreamSupported(sps))
		{
			if (!m_warnedUnsupported)
				cemuLog_log(LogType::Force, "H264 VAAPI: Unsupported stream format (only progressive 8-bit 4:2:0 is supported)");
			m_warnedUnsupported = true;
			EmitEmptyFrame(sliceIndex);
			return;
		}

		// (re)create the decoder if the stream properties changed
		const StreamConfig config = GetStreamConfig(sps);
		if (config.profile == VAProfileNone)
		{
			cemuLog_log(LogType::Force, "H264 VAAPI: Driver does not support the profile of this stream ({})", sps.profile_idc);
			EmitEmptyFrame(sliceIndex);
			return;
		}
		if (!m_hasDecodeResources || config.width != m_activeConfig.width || config.height != m_activeConfig.height || config.profile != m_activeConfig.profile || config.numSurfaces > m_activeConfig.numSurfaces)
		{
			if (m_hasDecodeResources)
				OutputAllPending();
			DestroyDecodeResources();
			cemuLog_log(LogType::H264, "H264 VAAPI: Creating decoder for {}x{} (profile {})", config.width, config.height, (int)config.profile);
			if (!CreateDecodeResources(config))
			{
				EmitEmptyFrame(sliceIndex);
				return;
			}
		}

		const nal_slice_header_t& firstHeader = parsed.sliceInfo[0].header;
		m_reorderDepth = GetReorderDepth(sps);
		if (firstHeader.IdrPicFlag)
		{
			OutputAllPending();
			UnmarkAllReferences();
			PruneDpb();
		}

		uint32 surfaceIndex;
		if (!AcquireSurface(surfaceIndex))
		{
			EmitEmptyFrame(sliceIndex);
			return;
		}

		DpbFrame curFrame;
		curFrame.surfaceIndex = surfaceIndex;
		curFrame.frameNum = firstHeader.frame_num;
		curFrame.topPoc = (sint32)firstHeader.calculated.TopFieldOrderCnt;
		curFrame.bottomPoc = (sint32)firstHeader.calculated.BottomFieldOrderCnt;
		curFrame.decodeOrder = m_decodeCounter++;
		curFrame.sliceIndex = sliceIndex;
		curFrame.needsOutput = true;
		curFrame.info.frameWidth = config.width;
		curFrame.info.frameHeight = config.height;
		if (H264_IsBotW() && config.width == 1920 && config.height == 1088)
			curFrame.info.frameHeight = 1080;
		curFrame.info.bytesPerRow = (config.width + 0xFF) & ~0xFF;
		curFrame.info.cropEnable = sps.frame_cropping_flag != 0;
		curFrame.info.cropTop = sps.frame_crop_top_offset;
		curFrame.info.cropBottom = sps.frame_crop_bottom_offset;
		curFrame.info.cropLeft = sps.frame_crop_left_offset;
		curFrame.info.cropRight = sps.frame_crop_right_offset;

		// picture level parameters
		const uint32 maxFrameNum = sps.getMaxFrameNum();
		VAPictureH264 curPic{};
		curPic.picture_id = m_surfaces[surfaceIndex];
		curPic.frame_idx = curFrame.frameNum;
		if (firstHeader.nal_ref_idc != 0)
			curPic.flags = (firstHeader.IdrPicFlag && firstHeader.long_term_reference_flag) ? VA_PICTURE_H264_LONG_TERM_REFERENCE : VA_PICTURE_H264_SHORT_TERM_REFERENCE;
		curPic.TopFieldOrderCnt = curFrame.topPoc;
		curPic.BottomFieldOrderCnt = curFrame.bottomPoc;

		VAPictureParameterBufferH264 pictureParams;
		BuildPictureParameters(sps, pps, firstHeader, curPic, pictureParams);
		uint32 numRefFrames = 0;
		for (const DpbFrame& frame : m_dpb)
		{
			if (frame.isReference() && numRefFrames < 16)
				pictureParams.ReferenceFrames[numRefFrames++] = MakeVAPicture(frame);
		}
		VAIQMatrixBufferH264 iqMatrix{};
		BuildIQMatrix(sps, pps, iqMatrix);

		// slices
		std::vector<VASliceParameterBufferH264> sliceParams;
		std::vector<std::pair<const uint8*, uint32>> sliceData;
		for (sint32 i = 0; i < parsed.sliceCount; i++)
		{
			const nal_slice_header_t& header = parsed.sliceInfo[i].header;
			if (header.redundant_pic_cnt != 0)
				continue;
			uint32 dataSize = parsed.sliceInfo[i].streamSubSize;
			const uint8* data = inputData + parsed.sliceInfo[i].streamSubOffset;
			while (dataSize > 1 && data[dataSize - 1] == 0) // trailing_zero_8bits
				dataSize--;

			VASliceParameterBufferH264 sp{};
			sp.slice_data_size = dataSize;
			sp.slice_data_offset = 0;
			sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
			uint32 bitOffset = header.sliceDataBitOffset;
			if (pps.entropy_coding_mode_flag)
				bitOffset = (bitOffset + 7) & ~7u; // cabac_alignment_one_bit
			sp.slice_data_bit_offset = (uint16)bitOffset;
			sp.first_mb_in_slice = (uint16)header.first_mb_in_slice;
			sp.slice_type = GetVASliceType(header.slice_type);
			sp.direct_spatial_mv_pred_flag = header.direct_spatial_mv_pred_flag;
			sp.num_ref_idx_l0_active_minus1 = (uint8)header.num_ref_idx_l0_active_minus1;
			sp.num_ref_idx_l1_active_minus1 = (uint8)header.num_ref_idx_l1_active_minus1;
			sp.cabac_init_idc = (uint8)header.cabac_init_idc;
			sp.slice_qp_delta = (sint8)header.slice_qp_delta;
			sp.disable_deblocking_filter_idc = (uint8)header.disable_deblocking_filter_idc;
			sp.slice_alpha_c0_offset_div2 = (sint8)header.slice_alpha_c0_offset_div2;
			sp.slice_beta_offset_div2 = (sint8)header.slice_beta_offset_div2;
			BuildRefPicLists(header, maxFrameNum, curFrame.frameNum, curFrame.poc(), sp.RefPicList0, sp.RefPicList1);

			if (header.hasPredWeightTable)
			{
				sp.luma_log2_weight_denom = header.luma_log2_weight_denom;
				sp.chroma_log2_weight_denom = header.chroma_log2_weight_denom;
				const uint32 numLists = header.slice_type.isSliceTypeB() ? 2 : 1;
				for (uint32 list = 0; list < numLists; list++)
				{
					uint8& lumaFlag = list == 0 ? sp.luma_weight_l0_flag : sp.luma_weight_l1_flag;
					uint8& chromaFlag = list == 0 ? sp.chroma_weight_l0_flag : sp.chroma_weight_l1_flag;
					sint16* lumaWeight = list == 0 ? sp.luma_weight_l0 : sp.luma_weight_l1;
					sint16* lumaOffset = list == 0 ? sp.luma_offset_l0 : sp.luma_offset_l1;
					sint16 (*chromaWeight)[2] = list == 0 ? sp.chroma_weight_l0 : sp.chroma_weight_l1;
					sint16 (*chromaOffset)[2] = list == 0 ? sp.chroma_offset_l0 : sp.chroma_offset_l1;
					const uint32 numRefs = std::min<uint32>((list == 0 ? header.num_ref_idx_l0_active_minus1 : header.num_ref_idx_l1_active_minus1) + 1, 32);
					for (uint32 r = 0; r < numRefs; r++)
					{
						const auto& pw = header.predWeight[list][r];
						lumaFlag |= pw.lumaWeightFlag;
						chromaFlag |= pw.chromaWeightFlag;
						lumaWeight[r] = (sint16)pw.lumaWeight;
						lumaOffset[r] = (sint16)pw.lumaOffset;
						for (int c = 0; c < 2; c++)
						{
							chromaWeight[r][c] = (sint16)pw.chromaWeight[c];
							chromaOffset[r][c] = (sint16)pw.chromaOffset[c];
						}
					}
				}
			}
			sliceParams.push_back(sp);
			sliceData.emplace_back(data, dataSize);
		}

		if (sliceParams.empty() || !SubmitPicture(m_surfaces[surfaceIndex], pictureParams, iqMatrix, sliceParams, sliceData))
			cemuLog_log(LogType::Force, "H264 VAAPI: Failed to decode picture");

		// reference marking happens after decoding. It may modify the frame_num/POC of the current frame (MMCO 5)
		if (firstHeader.nal_ref_idc != 0)
			MarkReferences(firstHeader, sps, curFrame);
		m_dpb.push_back(curFrame);

		while (GetPendingOutputCount() > m_reorderDepth)
			OutputOneFrame();
		PruneDpb();
	}

	void H264DecBackendVAAPI::Flush()
	{
		if (!m_hasDecodeResources)
			return;
		OutputAllPending();
		// the stream continues with a new IDR picture after a flush
		UnmarkAllReferences();
		PruneDpb();
	}
} // namespace H264
