#include "H264DecBackendThreaded.h"

namespace H264
{
	H264DecoderBackendThreaded::H264DecoderBackendThreaded()
	{
		m_decoderThread = std::thread(&H264DecoderBackendThreaded::DecoderThread, this);
	}

	H264DecoderBackendThreaded::~H264DecoderBackendThreaded()
	{
		StopDecoderThread();
	}

	void H264DecoderBackendThreaded::StopDecoderThread()
	{
		if (!m_decoderThread.joinable())
			return;
		m_threadShouldExit = true;
		m_decodeSem.increment();
		m_decoderThread.join();
	}

	void H264DecoderBackendThreaded::DecoderThread()
	{
		while (!m_threadShouldExit)
		{
			m_decodeSem.decrementWithWait();
			if (m_threadShouldExit)
				break;
			std::unique_lock _l(m_decodeQueueMtx);
			if (m_decodeQueue.empty())
				continue;
			uint32 decodeIndex = m_decodeQueue.front();
			m_decodeQueue.erase(m_decodeQueue.begin());
			_l.unlock();
			if (decodeIndex == CMD_FLUSH)
			{
				Flush();
				_l.lock();
				cemu_assert_debug(m_decodeQueue.empty()); // after flushing the queue should be empty since the sender is waiting for the flush to complete
				_l.unlock();
				coreinit::OSSignalEvent(m_flushEvt);
			}
			else
			{
				auto& decodedSlice = m_decodedSliceArray[decodeIndex];
				Decode(decodedSlice);
			}
		}
	}

} // namespace H264