#pragma once
#include "H264DecBackendThreaded.h"

namespace H264
{
	class H264DecBackendVAAPI : public H264DecoderBackendThreaded {
	  public:
		void Init(bool isBufferedMode) override;

	  protected:
		void Decode(DecodedSlice& decodedSlice) override;
		void Flush() override;
	};
}