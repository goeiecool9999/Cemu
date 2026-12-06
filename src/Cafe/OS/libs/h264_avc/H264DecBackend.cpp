#include "H264DecBackend.h"

#include "H264DecBackendIH264.h"
#include "H264DecBackendVAAPI.h"

namespace H264
{
	H264DecoderBackend* H264DecoderBackend::create()
	{
		switch (ActiveSettings::GetH264Backend())
		{
		case H264Backend::kIH264:
			return new H264DecBackendIH264();
		case H264Backend::kVAAPI:
			if (H264DecBackendVAAPI::IsAvailable())
				return new H264DecBackendVAAPI();
			cemuLog_log(LogType::Force, "H264: VAAPI is not available. Falling back to the software decoder");
			return new H264DecBackendIH264();
		default:
			return nullptr;
		}
	}
} // namespace H264