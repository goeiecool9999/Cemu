#pragma once
#include "H264DecBackend.h"

namespace H264
{
	// Decoder running on a separate thread
	class H264DecoderBackendThreaded : public H264DecoderBackend
	{
	public:
		H264DecoderBackendThreaded();
		virtual ~H264DecoderBackendThreaded();

	protected:
		void StopDecoderThread();


		// called from async worker thread
		virtual void Decode(DecodedSlice& decodedSlice) = 0;
		virtual void Flush() = 0;

	private:
		void DecoderThread();

		std::thread m_decoderThread;
		std::atomic_bool m_threadShouldExit{false};
	};
}