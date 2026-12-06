#pragma once
#include "H264DecBackendThreaded.h"
#include "H264VAAPIDefs.h"

namespace H264
{
	// Hardware H264 decoder using VA-API. libva is loaded at runtime (dlopen/LoadLibrary), so it is optional
	class H264DecBackendVAAPI : public H264DecoderBackendThreaded
	{
	  public:
		~H264DecBackendVAAPI() override;

		// returns true if libva can be loaded and a VA display with H264 decode support can be opened
		static bool IsAvailable();

		void Init(bool isBufferedMode) override;

	  protected:
		// called from async worker thread
		void Decode(DecodedSlice& decodedSlice) override;
		void Flush() override;

	  private:
		struct DpbFrame
		{
			uint32 surfaceIndex{};
			bool isShortTermRef{false};
			bool isLongTermRef{false};
			bool needsOutput{false};
			uint32 frameNum{};
			uint32 longTermFrameIdx{};
			sint32 topPoc{};
			sint32 bottomPoc{};
			uint64 decodeOrder{};
			uint32 sliceIndex{}; // entry in m_decodedSliceArray which receives the output of this frame
			DecodeResult info; // everything but the image data
			bool isReference() const { return isShortTermRef || isLongTermRef; }
			sint32 poc() const { return std::min(topPoc, bottomPoc); }
		};

		struct StreamConfig
		{
			uint32 width{};
			uint32 height{};
			uint32 numSurfaces{};
			VA::VAProfile profile{VA::VAProfileNone};
		};

		bool OpenDisplay();
		void CloseDisplay();
		VA::VAProfile SelectProfile(uint8 profileIdc) const;
		bool CreateDecodeResources(const StreamConfig& config);
		void DestroyDecodeResources();

		bool IsStreamSupported(const h264State_seq_parameter_set_t& sps) const;
		StreamConfig GetStreamConfig(const h264State_seq_parameter_set_t& sps) const;
		uint32 GetReorderDepth(const h264State_seq_parameter_set_t& sps) const;

		bool AcquireSurface(uint32& surfaceIndex);
		void PruneDpb();

		// reference picture management
		static sint32 GetFrameNumWrap(const DpbFrame& frame, uint32 curFrameNum, uint32 maxFrameNum);
		void BuildRefPicLists(const nal_slice_header_t& header, uint32 maxFrameNum, uint32 curFrameNum, sint32 curPoc, VA::VAPictureH264* list0, VA::VAPictureH264* list1) const;
		VA::VAPictureH264 MakeVAPicture(const DpbFrame& frame) const;
		void MarkReferences(const nal_slice_header_t& header, const h264State_seq_parameter_set_t& sps, DpbFrame& curFrame);
		void UnmarkAllReferences();
		void ApplyMemoryManagementOps(const nal_slice_header_t& header, uint32 maxFrameNum, DpbFrame& curFrame);

		// output
		void OutputOneFrame();
		void OutputAllPending();
		uint32 GetPendingOutputCount() const;
		void OutputFrame(DpbFrame& frame);
		void EmitEmptyFrame(uint32 sliceIndex);

		// decoding
		static void BuildIQMatrix(const h264State_seq_parameter_set_t& sps, const h264State_pic_parameter_set_t& pps, VA::VAIQMatrixBufferH264& iqMatrix);
		static void BuildPictureParameters(const h264State_seq_parameter_set_t& sps, const h264State_pic_parameter_set_t& pps, const nal_slice_header_t& header, const VA::VAPictureH264& curPic, VA::VAPictureParameterBufferH264& pp);
		bool SubmitPicture(VA::VASurfaceID target, const VA::VAPictureParameterBufferH264& pictureParams, const VA::VAIQMatrixBufferH264& iqMatrix, const std::vector<VA::VASliceParameterBufferH264>& sliceParams, const std::vector<std::pair<const uint8*, uint32>>& sliceData);

		VA::VADisplay m_display{nullptr};
		int m_drmFd{-1};
		bool m_isBufferedMode{false};

		StreamConfig m_activeConfig;
		bool m_hasDecodeResources{false};
		VA::VAConfigID m_config{VA::VA_INVALID_ID};
		VA::VAContextID m_context{VA::VA_INVALID_ID};
		std::vector<VA::VASurfaceID> m_surfaces;
		std::vector<uint32> m_freeSurfaces;
		VA::VAImage m_image{};
		bool m_hasImage{false};

		std::vector<DpbFrame> m_dpb; // frames which are used for reference and/or waiting for output
		uint64 m_decodeCounter{0};
		uint32 m_reorderDepth{0};
		uint32 m_maxLongTermFrameIdxPlus1{0};

		h264ParserState_t m_parserState{};
		std::unique_ptr<h264ParserOutput_t> m_parserOutput;
		bool m_warnedUnsupported{false};
	};
} // namespace H264
