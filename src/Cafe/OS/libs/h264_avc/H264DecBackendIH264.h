#pragma once
#include "H264DecBackendThreaded.h"

extern "C"
{
#include "../dependencies/ih264d/common/ih264_typedefs.h"
#include "../dependencies/ih264d/decoder/ih264d.h"
}

namespace H264
{
	class H264DecBackendIH264 : public H264DecoderBackendThreaded
	{
		static void* ivd_aligned_malloc(void* ctxt, WORD32 alignment, WORD32 size);

		static void ivd_aligned_free(void* ctxt, void* buf);

	  public:
		~H264DecBackendIH264() override;

		void Init(bool isBufferedMode) override;

		void Destroy();

		void PushDecodedFrame(ivd_video_decode_op_t& s_dec_op);

	protected:
		// called from async worker thread
		void Decode(DecodedSlice& decodedSlice) override;

		void Flush() override;

		void CopyImageToResultBuffer(uint8* yIn, uint8* uvIn, uint8* bufOut, ivd_video_decode_op_t& decodeInfo);

	  private:
		void SetDecoderCoreCount(uint32 coreCount);

		bool DetermineBufferSizes(void* data, uint32 length, uint32& numByteConsumed);

		void ReinitBuffers();

		void ResetDecoder();

		void UpdateParameters(bool headerDecodeOnly);

	  private:
		iv_obj_t* m_codecCtx{nullptr};
		bool m_hasBufferSizeInfo{false};
		bool m_isBufferedMode{false};
		uint32 m_numDecodedFrames{0};
		std::vector<std::vector<uint8>> m_displayBuf;
	};
} // namespace H264