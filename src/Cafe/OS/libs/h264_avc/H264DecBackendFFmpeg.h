#pragma once
#include "H264DecBackendThreaded.h"

struct AVCodecContext;
struct AVBufferRef;
struct AVFrame;
struct AVPacket;

namespace H264
{
	// H264 decoding via FFmpeg (libavcodec). The libraries are loaded at runtime. Hardware decoding (VAAPI, D3D11VA, VideoToolbox, ...) is used if available, otherwise FFmpeg's software decoder is used.
	class H264DecBackendFFmpeg : public H264DecoderBackendThreaded
	{
	  public:
		~H264DecBackendFFmpeg() override;

		// true if the FFmpeg libraries can be loaded
		static bool IsAvailable();

		void Init(bool isBufferedMode) override;

	  protected:
		// called from async worker thread
		void Decode(DecodedSlice& decodedSlice) override;
		void Flush() override;

	  private:
		bool OpenDecoder(bool allowHardware);
		void CloseDecoder();
		void ReceiveFrames();
		void OutputFrame(uint32 slotIndex, const AVFrame* frame, const AVFrame* cropSource);
		void OutputEmptyFrame(uint32 slotIndex);
		void DropOverduePendingSlots(size_t maxPending);

		AVCodecContext* m_ctx{nullptr};
		AVBufferRef* m_hwDeviceCtx{nullptr};
		AVFrame* m_frame{nullptr};
		AVFrame* m_swFrame{nullptr};
		AVPacket* m_packet{nullptr};
		int m_hwPixFmt{-1}; // AVPixelFormat of the hardware frames, -1 when decoding in software

		bool m_isBufferedMode{false};
		bool m_hasDecodedFrame{false}; // set once the current decoder instance produced a frame
		// decoded slice indices that were sent to the decoder but have not been output yet. The H264 API expects one output per input, so slots that are overdue get an empty frame
		std::vector<uint32> m_pendingSlots;
		DecodeResult m_lastFrameInfo; // size/crop of the last output frame, used for empty frames
	};
} // namespace H264
