#include "H264DecBackendFFmpeg.h"

#if HAS_FFMPEG

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
}

#if BOOST_OS_WINDOWS
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

namespace H264
{
	bool H264_IsBotW();

	namespace
	{
		// The structs of FFmpeg (AVCodecContext, AVFrame, ...) change between major versions. We therefore only load the library version that matches the headers we were compiled against
		constexpr int kMaxHwDecoderThreads = 1;
		constexpr int kMaxSwDecoderThreads = 4;
		// The game requests one output per input in non-buffered mode and has at most 5 inputs in flight in buffered mode
		constexpr size_t kMaxPendingFramesBuffered = 5;

#define FFMPEG_STR2(x) #x
#define FFMPEG_STR(x) FFMPEG_STR2(x)

		struct FFmpegFunctions
		{
			decltype(&::avcodec_version) avcodec_version;
			decltype(&::avcodec_find_decoder) avcodec_find_decoder;
			decltype(&::avcodec_alloc_context3) avcodec_alloc_context3;
			decltype(&::avcodec_free_context) avcodec_free_context;
			decltype(&::avcodec_open2) avcodec_open2;
			decltype(&::avcodec_send_packet) avcodec_send_packet;
			decltype(&::avcodec_receive_frame) avcodec_receive_frame;
			decltype(&::avcodec_flush_buffers) avcodec_flush_buffers;
			decltype(&::avcodec_get_hw_config) avcodec_get_hw_config;
			decltype(&::avcodec_default_get_format) avcodec_default_get_format;
			decltype(&::av_packet_alloc) av_packet_alloc;
			decltype(&::av_packet_free) av_packet_free;
			decltype(&::av_packet_unref) av_packet_unref;
			decltype(&::av_new_packet) av_new_packet;
			decltype(&::avutil_version) avutil_version;
			decltype(&::av_log_set_level) av_log_set_level;
			decltype(&::av_frame_alloc) av_frame_alloc;
			decltype(&::av_frame_free) av_frame_free;
			decltype(&::av_frame_unref) av_frame_unref;
			decltype(&::av_buffer_ref) av_buffer_ref;
			decltype(&::av_buffer_unref) av_buffer_unref;
			decltype(&::av_hwdevice_ctx_create) av_hwdevice_ctx_create;
			decltype(&::av_hwdevice_get_type_name) av_hwdevice_get_type_name;
			decltype(&::av_hwframe_transfer_data) av_hwframe_transfer_data;
		};

		void* OpenLibrary(const std::string& path)
		{
#if BOOST_OS_WINDOWS
			return (void*)LoadLibraryA(path.c_str());
#else
			return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
		}

		void* GetLibrarySymbol(void* lib, const char* name)
		{
#if BOOST_OS_WINDOWS
			return (void*)GetProcAddress((HMODULE)lib, name);
#else
			return dlsym(lib, name);
#endif
		}

		std::string GetLibraryFileName(const char* name, const char* major)
		{
#if BOOST_OS_WINDOWS
			return fmt::format("{}-{}.dll", name, major);
#elif BOOST_OS_MACOS
			return fmt::format("lib{}.{}.dylib", name, major);
#else
			return fmt::format("lib{}.so.{}", name, major);
#endif
		}

		const FFmpegFunctions* LoadFFmpeg()
		{
			static FFmpegFunctions functions{};
			static const bool isLoaded = []() {
				std::vector<std::string> searchDirs = {""};
#if BOOST_OS_MACOS
				// dlopen only searches the default paths. Homebrew installs to different locations depending on the CPU architecture
				searchDirs = {"", "@executable_path/../Frameworks/", "/opt/homebrew/lib/", "/usr/local/lib/"};
#endif
				const std::string avcodecName = GetLibraryFileName("avcodec", FFMPEG_STR(LIBAVCODEC_VERSION_MAJOR));
				const std::string avutilName = GetLibraryFileName("avutil", FFMPEG_STR(LIBAVUTIL_VERSION_MAJOR));
				void* avcodecLib = nullptr;
				void* avutilLib = nullptr;
				for (const std::string& dir : searchDirs)
				{
					avcodecLib = OpenLibrary(dir + avcodecName);
					avutilLib = avcodecLib ? OpenLibrary(dir + avutilName) : nullptr;
					if (avcodecLib && avutilLib)
						break;
				}
				if (!avcodecLib || !avutilLib)
				{
					cemuLog_log(LogType::H264, "H264 FFmpeg: Unable to load {} and {}", avcodecName, avutilName);
					return false;
				}
				bool hasAll = true;
				auto load = [&hasAll](void* lib, auto& target, const char* name) {
					target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(GetLibrarySymbol(lib, name));
					if (!target)
					{
						cemuLog_log(LogType::H264, "H264 FFmpeg: Missing function {}", name);
						hasAll = false;
					}
				};
#define LOAD_FFMPEG(lib, name) load(lib, functions.name, #name)
				LOAD_FFMPEG(avcodecLib, avcodec_version);
				LOAD_FFMPEG(avcodecLib, avcodec_find_decoder);
				LOAD_FFMPEG(avcodecLib, avcodec_alloc_context3);
				LOAD_FFMPEG(avcodecLib, avcodec_free_context);
				LOAD_FFMPEG(avcodecLib, avcodec_open2);
				LOAD_FFMPEG(avcodecLib, avcodec_send_packet);
				LOAD_FFMPEG(avcodecLib, avcodec_receive_frame);
				LOAD_FFMPEG(avcodecLib, avcodec_flush_buffers);
				LOAD_FFMPEG(avcodecLib, avcodec_get_hw_config);
				LOAD_FFMPEG(avcodecLib, avcodec_default_get_format);
				LOAD_FFMPEG(avcodecLib, av_packet_alloc);
				LOAD_FFMPEG(avcodecLib, av_packet_free);
				LOAD_FFMPEG(avcodecLib, av_packet_unref);
				LOAD_FFMPEG(avcodecLib, av_new_packet);
				LOAD_FFMPEG(avutilLib, avutil_version);
				LOAD_FFMPEG(avutilLib, av_log_set_level);
				LOAD_FFMPEG(avutilLib, av_frame_alloc);
				LOAD_FFMPEG(avutilLib, av_frame_free);
				LOAD_FFMPEG(avutilLib, av_frame_unref);
				LOAD_FFMPEG(avutilLib, av_buffer_ref);
				LOAD_FFMPEG(avutilLib, av_buffer_unref);
				LOAD_FFMPEG(avutilLib, av_hwdevice_ctx_create);
				LOAD_FFMPEG(avutilLib, av_hwdevice_get_type_name);
				LOAD_FFMPEG(avutilLib, av_hwframe_transfer_data);
#undef LOAD_FFMPEG
				if (!hasAll)
					return false;
				if (AV_VERSION_MAJOR(functions.avcodec_version()) != LIBAVCODEC_VERSION_MAJOR || AV_VERSION_MAJOR(functions.avutil_version()) != LIBAVUTIL_VERSION_MAJOR)
				{
					cemuLog_log(LogType::H264, "H264 FFmpeg: Library version mismatch");
					return false;
				}
				functions.av_log_set_level(AV_LOG_ERROR);
				return true;
			}();
			return isLoaded ? &functions : nullptr;
		}

		bool IsSupportedHwDeviceType(AVHWDeviceType type)
		{
			switch (type)
			{
			case AV_HWDEVICE_TYPE_VAAPI:
			case AV_HWDEVICE_TYPE_VDPAU:
			case AV_HWDEVICE_TYPE_CUDA:
			case AV_HWDEVICE_TYPE_D3D11VA:
			case AV_HWDEVICE_TYPE_DXVA2:
			case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
				return true;
			default:
				return false;
			}
		}

		// ctx->opaque points to the AVPixelFormat of the hardware frames (or -1 for software decoding)
		AVPixelFormat GetFormatCallback(AVCodecContext* ctx, const AVPixelFormat* formats)
		{
			const int hwPixFmt = *static_cast<const int*>(ctx->opaque);
			for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; format++)
			{
				if ((int)*format == hwPixFmt)
					return *format;
			}
			return LoadFFmpeg()->avcodec_default_get_format(ctx, formats);
		}
	} // namespace

	bool H264DecBackendFFmpeg::IsAvailable()
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		return ff && ff->avcodec_find_decoder(AV_CODEC_ID_H264);
	}

	H264DecBackendFFmpeg::~H264DecBackendFFmpeg()
	{
		StopDecoderThread();
		CloseDecoder();
		const FFmpegFunctions* ff = LoadFFmpeg();
		ff->av_frame_free(&m_frame);
		ff->av_frame_free(&m_swFrame);
		ff->av_packet_free(&m_packet);
	}

	void H264DecBackendFFmpeg::Init(bool isBufferedMode)
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		m_isBufferedMode = isBufferedMode;
		m_frame = ff->av_frame_alloc();
		m_swFrame = ff->av_frame_alloc();
		m_packet = ff->av_packet_alloc();
		if (!OpenDecoder(true))
			cemuLog_log(LogType::Force, "H264: Failed to open FFmpeg decoder");
	}

	bool H264DecBackendFFmpeg::OpenDecoder(bool allowHardware)
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		const AVCodec* codec = ff->avcodec_find_decoder(AV_CODEC_ID_H264);
		if (!codec)
			return false;
		m_ctx = ff->avcodec_alloc_context3(codec);
		if (!m_ctx)
			return false;

		m_hwPixFmt = -1;
		if (allowHardware)
		{
			for (int i = 0;; i++)
			{
				const AVCodecHWConfig* config = ff->avcodec_get_hw_config(codec, i);
				if (!config)
					break;
				if (!(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) || !IsSupportedHwDeviceType(config->device_type))
					continue;
				if (ff->av_hwdevice_ctx_create(&m_hwDeviceCtx, config->device_type, nullptr, nullptr, 0) < 0)
					continue;
				cemuLog_log(LogType::H264, "H264 FFmpeg: Using hardware decoding ({})", ff->av_hwdevice_get_type_name(config->device_type));
				m_hwPixFmt = config->pix_fmt;
				m_ctx->hw_device_ctx = ff->av_buffer_ref(m_hwDeviceCtx);
				m_ctx->get_format = GetFormatCallback;
				break;
			}
		}
		if (m_hwPixFmt < 0)
			cemuLog_log(LogType::H264, "H264 FFmpeg: Using software decoding");

		m_ctx->opaque = &m_hwPixFmt;
		// output the full coded picture. The game applies the cropping on its own
		m_ctx->apply_cropping = 0;
		if (!m_isBufferedMode)
			m_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY; // output frames right away, without reordering
		m_ctx->thread_type = FF_THREAD_SLICE; // frame threading would delay the output
		m_ctx->thread_count = m_hwPixFmt >= 0 ? kMaxHwDecoderThreads : kMaxSwDecoderThreads;

		if (ff->avcodec_open2(m_ctx, codec, nullptr) < 0)
		{
			CloseDecoder();
			return false;
		}
		return true;
	}

	void H264DecBackendFFmpeg::CloseDecoder()
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		if (m_ctx)
			ff->avcodec_free_context(&m_ctx);
		if (m_hwDeviceCtx)
			ff->av_buffer_unref(&m_hwDeviceCtx);
		m_hwPixFmt = -1;
		m_hasDecodedFrame = false;
	}

	void H264DecBackendFFmpeg::Decode(DecodedSlice& decodedSlice)
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		const uint32 slotIndex = (uint32)std::distance(m_decodedSliceArray.data(), &decodedSlice);
		if (!m_ctx)
		{
			OutputEmptyFrame(slotIndex);
			return;
		}

		auto sendPacket = [&]() -> int {
			if (ff->av_new_packet(m_packet, (int)decodedSlice.dataToDecode.m_length) < 0)
				return AVERROR(ENOMEM);
			memcpy(m_packet->data, decodedSlice.dataToDecode.m_data, decodedSlice.dataToDecode.m_length);
			m_packet->pts = slotIndex; // the slot index is passed through the decoder so we can tell which input an output frame belongs to
			int result = ff->avcodec_send_packet(m_ctx, m_packet);
			ff->av_packet_unref(m_packet);
			return result;
		};

		int result = sendPacket();
		if (result < 0 && m_hwPixFmt >= 0 && !m_hasDecodedFrame)
		{
			// hardware decoding doesn't work for this stream, switch to software decoding
			cemuLog_log(LogType::Force, "H264: Hardware decoding failed. Falling back to software decoding");
			CloseDecoder();
			if (OpenDecoder(false))
				result = sendPacket();
		}
		if (result < 0)
		{
			cemuLog_log(LogType::Force, "H264: FFmpeg failed to decode frame (error {})", result);
			OutputEmptyFrame(slotIndex);
			return;
		}
		m_pendingSlots.push_back(slotIndex);
		ReceiveFrames();
		DropOverduePendingSlots(m_isBufferedMode ? kMaxPendingFramesBuffered : 0);
	}

	void H264DecBackendFFmpeg::Flush()
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		if (m_ctx)
		{
			ff->avcodec_send_packet(m_ctx, nullptr); // enter draining mode
			ReceiveFrames();
			ff->avcodec_flush_buffers(m_ctx); // allows decoding to resume after the flush
		}
		DropOverduePendingSlots(0);
	}

	void H264DecBackendFFmpeg::ReceiveFrames()
	{
		const FFmpegFunctions* ff = LoadFFmpeg();
		while (ff->avcodec_receive_frame(m_ctx, m_frame) >= 0)
		{
			m_hasDecodedFrame = true;
			auto it = std::find(m_pendingSlots.begin(), m_pendingSlots.end(), (uint32)m_frame->pts);
			if (it != m_pendingSlots.end())
			{
				const uint32 slotIndex = *it;
				m_pendingSlots.erase(it);
				if (m_frame->format == m_hwPixFmt)
				{
					m_swFrame->format = AV_PIX_FMT_NV12;
					if (ff->av_hwframe_transfer_data(m_swFrame, m_frame, 0) >= 0)
						OutputFrame(slotIndex, m_swFrame, m_frame);
					else
						OutputEmptyFrame(slotIndex);
					ff->av_frame_unref(m_swFrame);
				}
				else
				{
					OutputFrame(slotIndex, m_frame, m_frame);
				}
			}
			// else: frame of an input that already received an empty frame
			ff->av_frame_unref(m_frame);
		}
	}

	void H264DecBackendFFmpeg::DropOverduePendingSlots(size_t maxPending)
	{
		while (m_pendingSlots.size() > maxPending)
		{
			const uint32 slotIndex = m_pendingSlots.front();
			m_pendingSlots.erase(m_pendingSlots.begin());
			OutputEmptyFrame(slotIndex);
		}
	}

	// frame contains the pixel data (NV12 or YUV420P), cropSource the frame the cropping rectangle is taken from
	void H264DecBackendFFmpeg::OutputFrame(uint32 slotIndex, const AVFrame* frame, const AVFrame* cropSource)
	{
		if (frame->format != AV_PIX_FMT_NV12 && frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P)
		{
			cemuLog_logOnce(LogType::Force, "H264: Unsupported pixel format {}. Only 8-bit 4:2:0 streams are supported", frame->format);
			OutputEmptyFrame(slotIndex);
			return;
		}

		const uint32 width = frame->width;
		uint32 height = frame->height;
		if (H264_IsBotW() && width == 1920 && height == 1088)
			height = 1080;
		const uint32 outputStride = (width + 0xFF) & ~0xFF;

		// copy the image outside of the lock since it's an expensive operation
		uint8* outputBuffer = (uint8*)m_decodedSliceArray[slotIndex].result.imageOutput;
		const uint8* yIn = frame->data[0];
		uint8* yOut = outputBuffer;
		for (uint32 row = 0; row < height; row++)
		{
			memcpy(yOut, yIn + (size_t)row * frame->linesize[0], width);
			yOut += outputStride;
		}
		uint8* uvOut = outputBuffer + (size_t)outputStride * height;
		for (uint32 row = 0; row < height / 2; row++)
		{
			if (frame->format == AV_PIX_FMT_NV12)
			{
				memcpy(uvOut, frame->data[1] + (size_t)row * frame->linesize[1], width);
			}
			else
			{
				const uint8* uIn = frame->data[1] + (size_t)row * frame->linesize[1];
				const uint8* vIn = frame->data[2] + (size_t)row * frame->linesize[2];
				for (uint32 x = 0; x < width / 2; x++)
				{
					uvOut[x * 2 + 0] = uIn[x];
					uvOut[x * 2 + 1] = vIn[x];
				}
			}
			uvOut += outputStride;
		}

		// the game expects the raw crop values of the SPS, which are in units of 2 pixels
		DecodeResult info;
		info.frameWidth = width;
		info.frameHeight = height;
		info.bytesPerRow = outputStride;
		info.cropEnable = cropSource->crop_left || cropSource->crop_right || cropSource->crop_top || cropSource->crop_bottom;
		info.cropLeft = (sint32)(cropSource->crop_left / 2);
		info.cropRight = (sint32)(cropSource->crop_right / 2);
		info.cropTop = (sint32)(cropSource->crop_top / 2);
		info.cropBottom = (sint32)(cropSource->crop_bottom / 2);
		m_lastFrameInfo = info;

		std::unique_lock _l(m_decodeQueueMtx);
		DecodeResult& result = m_decodedSliceArray[slotIndex].result;
		result.isDecoded = true;
		result.hasFrame = true;
		result.frameWidth = info.frameWidth;
		result.frameHeight = info.frameHeight;
		result.bytesPerRow = info.bytesPerRow;
		result.cropEnable = info.cropEnable;
		result.cropLeft = info.cropLeft;
		result.cropRight = info.cropRight;
		result.cropTop = info.cropTop;
		result.cropBottom = info.cropBottom;
		m_displayQueue.push_back(slotIndex);
		_l.unlock();
		coreinit::OSSignalEvent(m_displayQueueEvt);
	}

	// Outputs a black frame for inputs that didn't produce a picture (decode errors, unsupported streams)
	void H264DecBackendFFmpeg::OutputEmptyFrame(uint32 slotIndex)
	{
		uint8* outputBuffer = (uint8*)m_decodedSliceArray[slotIndex].result.imageOutput;
		const DecodeResult& info = m_lastFrameInfo;
		const bool hasSize = outputBuffer && info.frameWidth > 0 && info.frameHeight > 0;
		if (hasSize)
		{
			const size_t lumaSize = (size_t)info.bytesPerRow * info.frameHeight;
			memset(outputBuffer, 16, lumaSize);
			memset(outputBuffer + lumaSize, 128, lumaSize / 2);
		}

		std::unique_lock _l(m_decodeQueueMtx);
		DecodeResult& result = m_decodedSliceArray[slotIndex].result;
		result.isDecoded = true;
		result.hasFrame = false;
		if (hasSize)
		{
			result.frameWidth = info.frameWidth;
			result.frameHeight = info.frameHeight;
			result.bytesPerRow = info.bytesPerRow;
			result.cropEnable = info.cropEnable;
			result.cropLeft = info.cropLeft;
			result.cropRight = info.cropRight;
			result.cropTop = info.cropTop;
			result.cropBottom = info.cropBottom;
		}
		m_displayQueue.push_back(slotIndex);
		_l.unlock();
		coreinit::OSSignalEvent(m_displayQueueEvt);
	}
} // namespace H264

#else // !HAS_FFMPEG

namespace H264
{
	H264DecBackendFFmpeg::~H264DecBackendFFmpeg()
	{
		StopDecoderThread();
	}

	bool H264DecBackendFFmpeg::IsAvailable()
	{
		return false;
	}

	void H264DecBackendFFmpeg::Init(bool isBufferedMode)
	{
		cemu_assert_unimplemented();
	}

	void H264DecBackendFFmpeg::Decode(DecodedSlice& decodedSlice)
	{
	}

	void H264DecBackendFFmpeg::Flush()
	{
	}
} // namespace H264

#endif
