#include "H264DecBackend.h"

#include "H264DecBackendIH264.h"
#include "H264DecBackendFFmpeg.h"

namespace H264
{
	H264DecoderBackend* H264DecoderBackend::create()
	{
		switch (ActiveSettings::GetH264Backend())
		{
		case H264Backend::kIH264:
			return new H264DecBackendIH264();
		case H264Backend::kFFmpeg:
			if (H264DecBackendFFmpeg::IsAvailable())
				return new H264DecBackendFFmpeg();
			cemuLog_logOnce(LogType::Force, "H264: FFmpeg is not available. Falling back to the built-in decoder");
			return new H264DecBackendIH264();
		default:
			return nullptr;
		}
	}
} // namespace H264