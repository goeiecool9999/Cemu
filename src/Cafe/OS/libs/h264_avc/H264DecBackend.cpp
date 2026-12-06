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
			return new H264DecBackendVAAPI();
		default:
			return nullptr;
		}
	}
} // namespace H264