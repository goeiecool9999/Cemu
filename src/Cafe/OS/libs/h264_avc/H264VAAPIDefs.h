#pragma once

// Minimal ABI-compatible subset of the libva (VA-API) headers needed for H264 decoding.
// libva is loaded at runtime, so no libva headers or libraries are required to build Cemu.
// Layouts mirror va/va.h (libva 2.x, libva.so.2). Bitfield unions are exposed as plain integers
// (see the VAAPI_* shift constants) because bitfield layout is compiler dependent.

namespace H264::VA
{
	using VAStatus = int;
	using VADisplay = void*;
	using VAGenericID = unsigned int;
	using VAConfigID = VAGenericID;
	using VAContextID = VAGenericID;
	using VASurfaceID = VAGenericID;
	using VABufferID = VAGenericID;
	using VAImageID = VAGenericID;

	constexpr VAStatus VA_STATUS_SUCCESS = 0;
	constexpr unsigned int VA_INVALID_ID = 0xFFFFFFFF;
	constexpr VASurfaceID VA_INVALID_SURFACE = VA_INVALID_ID;
	constexpr unsigned int VA_PROGRESSIVE = 0x1;
	constexpr unsigned int VA_RT_FORMAT_YUV420 = 0x1;
	constexpr uint32 VA_SLICE_DATA_FLAG_ALL = 0;

	constexpr uint32 VA_FOURCC_NV12 = 'N' | ('V' << 8) | ('1' << 16) | ('2' << 24);

	enum VAProfile : int
	{
		VAProfileNone = -1,
		VAProfileH264Baseline = 5,
		VAProfileH264Main = 6,
		VAProfileH264High = 7,
		VAProfileH264ConstrainedBaseline = 13,
	};

	enum VAEntrypoint : int
	{
		VAEntrypointVLD = 1,
	};

	enum VAConfigAttribType : int
	{
		VAConfigAttribRTFormat = 0,
	};

	enum VABufferType : int
	{
		VAPictureParameterBufferType = 0,
		VAIQMatrixBufferType = 1,
		VASliceParameterBufferType = 4,
		VASliceDataBufferType = 5,
	};

	constexpr int VA_PADDING_LOW = 4;
	constexpr int VA_PADDING_MEDIUM = 8;

	constexpr uint32 VA_PICTURE_H264_INVALID = 0x1;
	constexpr uint32 VA_PICTURE_H264_SHORT_TERM_REFERENCE = 0x8;
	constexpr uint32 VA_PICTURE_H264_LONG_TERM_REFERENCE = 0x10;

	struct VAConfigAttrib
	{
		VAConfigAttribType type;
		uint32 value;
	};

	struct VAImageFormat
	{
		uint32 fourcc;
		uint32 byte_order;
		uint32 bits_per_pixel;
		uint32 depth;
		uint32 red_mask;
		uint32 green_mask;
		uint32 blue_mask;
		uint32 alpha_mask;
		uint32 va_reserved[VA_PADDING_LOW];
	};

	struct VAImage
	{
		VAImageID image_id;
		VAImageFormat format;
		VABufferID buf;
		uint16 width;
		uint16 height;
		uint32 data_size;
		uint32 num_planes;
		uint32 pitches[3];
		uint32 offsets[3];
		sint32 num_palette_entries;
		sint32 entry_bytes;
		sint8 component_order[4];
		uint32 va_reserved[VA_PADDING_LOW];
	};

	struct VAPictureH264
	{
		VASurfaceID picture_id;
		uint32 frame_idx;
		uint32 flags;
		sint32 TopFieldOrderCnt;
		sint32 BottomFieldOrderCnt;
		uint32 va_reserved[VA_PADDING_LOW];
	};

	// shifts of the bits in VAPictureParameterBufferH264::seq_fields
	constexpr uint32 VA_SEQ_CHROMA_FORMAT_IDC_SHIFT = 0; // 2 bits
	constexpr uint32 VA_SEQ_RESIDUAL_COLOUR_TRANSFORM_FLAG_SHIFT = 2;
	constexpr uint32 VA_SEQ_GAPS_IN_FRAME_NUM_VALUE_ALLOWED_FLAG_SHIFT = 3;
	constexpr uint32 VA_SEQ_FRAME_MBS_ONLY_FLAG_SHIFT = 4;
	constexpr uint32 VA_SEQ_MB_ADAPTIVE_FRAME_FIELD_FLAG_SHIFT = 5;
	constexpr uint32 VA_SEQ_DIRECT_8X8_INFERENCE_FLAG_SHIFT = 6;
	constexpr uint32 VA_SEQ_MIN_LUMA_BI_PRED_SIZE_8X8_SHIFT = 7;
	constexpr uint32 VA_SEQ_LOG2_MAX_FRAME_NUM_MINUS4_SHIFT = 8; // 4 bits
	constexpr uint32 VA_SEQ_PIC_ORDER_CNT_TYPE_SHIFT = 12; // 2 bits
	constexpr uint32 VA_SEQ_LOG2_MAX_PIC_ORDER_CNT_LSB_MINUS4_SHIFT = 14; // 4 bits
	constexpr uint32 VA_SEQ_DELTA_PIC_ORDER_ALWAYS_ZERO_FLAG_SHIFT = 18;

	// shifts of the bits in VAPictureParameterBufferH264::pic_fields
	constexpr uint32 VA_PIC_ENTROPY_CODING_MODE_FLAG_SHIFT = 0;
	constexpr uint32 VA_PIC_WEIGHTED_PRED_FLAG_SHIFT = 1;
	constexpr uint32 VA_PIC_WEIGHTED_BIPRED_IDC_SHIFT = 2; // 2 bits
	constexpr uint32 VA_PIC_TRANSFORM_8X8_MODE_FLAG_SHIFT = 4;
	constexpr uint32 VA_PIC_FIELD_PIC_FLAG_SHIFT = 5;
	constexpr uint32 VA_PIC_CONSTRAINED_INTRA_PRED_FLAG_SHIFT = 6;
	constexpr uint32 VA_PIC_ORDER_PRESENT_FLAG_SHIFT = 7;
	constexpr uint32 VA_PIC_DEBLOCKING_FILTER_CONTROL_PRESENT_FLAG_SHIFT = 8;
	constexpr uint32 VA_PIC_REDUNDANT_PIC_CNT_PRESENT_FLAG_SHIFT = 9;
	constexpr uint32 VA_PIC_REFERENCE_PIC_FLAG_SHIFT = 10;

	struct VAPictureParameterBufferH264
	{
		VAPictureH264 CurrPic;
		VAPictureH264 ReferenceFrames[16];
		uint16 picture_width_in_mbs_minus1;
		uint16 picture_height_in_mbs_minus1;
		uint8 bit_depth_luma_minus8;
		uint8 bit_depth_chroma_minus8;
		uint8 num_ref_frames;
		uint32 seq_fields;
		uint8 num_slice_groups_minus1; // deprecated
		uint8 slice_group_map_type; // deprecated
		uint16 slice_group_change_rate_minus1; // deprecated
		sint8 pic_init_qp_minus26;
		sint8 pic_init_qs_minus26;
		sint8 chroma_qp_index_offset;
		sint8 second_chroma_qp_index_offset;
		uint32 pic_fields;
		uint16 frame_num;
		uint32 va_reserved[VA_PADDING_MEDIUM];
	};

	struct VAIQMatrixBufferH264
	{
		uint8 ScalingList4x4[6][16]; // raster scan order
		uint8 ScalingList8x8[2][64]; // raster scan order
		uint32 va_reserved[VA_PADDING_LOW];
	};

	struct VASliceParameterBufferH264
	{
		uint32 slice_data_size;
		uint32 slice_data_offset;
		uint32 slice_data_flag;
		uint16 slice_data_bit_offset;
		uint16 first_mb_in_slice;
		uint8 slice_type;
		uint8 direct_spatial_mv_pred_flag;
		uint8 num_ref_idx_l0_active_minus1;
		uint8 num_ref_idx_l1_active_minus1;
		uint8 cabac_init_idc;
		sint8 slice_qp_delta;
		uint8 disable_deblocking_filter_idc;
		sint8 slice_alpha_c0_offset_div2;
		sint8 slice_beta_offset_div2;
		VAPictureH264 RefPicList0[32];
		VAPictureH264 RefPicList1[32];
		uint8 luma_log2_weight_denom;
		uint8 chroma_log2_weight_denom;
		uint8 luma_weight_l0_flag;
		sint16 luma_weight_l0[32];
		sint16 luma_offset_l0[32];
		uint8 chroma_weight_l0_flag;
		sint16 chroma_weight_l0[32][2];
		sint16 chroma_offset_l0[32][2];
		uint8 luma_weight_l1_flag;
		sint16 luma_weight_l1[32];
		sint16 luma_offset_l1[32];
		uint8 chroma_weight_l1_flag;
		sint16 chroma_weight_l1[32][2];
		sint16 chroma_offset_l1[32][2];
		uint32 va_reserved[VA_PADDING_LOW];
	};

	using VAMessageCallback = void (*)(void* userContext, const char* message);

	// entry points resolved with dlsym/GetProcAddress
	struct LibVAFunctions
	{
		// libva
		VAStatus (*vaInitialize)(VADisplay dpy, int* majorVersion, int* minorVersion);
		VAStatus (*vaTerminate)(VADisplay dpy);
		const char* (*vaErrorStr)(VAStatus errorCode);
		VAMessageCallback (*vaSetErrorCallback)(VADisplay dpy, VAMessageCallback callback, void* userContext);
		VAMessageCallback (*vaSetInfoCallback)(VADisplay dpy, VAMessageCallback callback, void* userContext);
		int (*vaMaxNumEntrypoints)(VADisplay dpy);
		VAStatus (*vaQueryConfigEntrypoints)(VADisplay dpy, VAProfile profile, VAEntrypoint* entrypointList, int* numEntrypoints);
		VAStatus (*vaGetConfigAttributes)(VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint, VAConfigAttrib* attribList, int numAttribs);
		VAStatus (*vaCreateConfig)(VADisplay dpy, VAProfile profile, VAEntrypoint entrypoint, VAConfigAttrib* attribList, int numAttribs, VAConfigID* configId);
		VAStatus (*vaDestroyConfig)(VADisplay dpy, VAConfigID configId);
		VAStatus (*vaCreateSurfaces)(VADisplay dpy, unsigned int format, unsigned int width, unsigned int height, VASurfaceID* surfaces, unsigned int numSurfaces, void* attribList, unsigned int numAttribs);
		VAStatus (*vaDestroySurfaces)(VADisplay dpy, VASurfaceID* surfaces, int numSurfaces);
		VAStatus (*vaCreateContext)(VADisplay dpy, VAConfigID configId, int pictureWidth, int pictureHeight, int flag, VASurfaceID* renderTargets, int numRenderTargets, VAContextID* context);
		VAStatus (*vaDestroyContext)(VADisplay dpy, VAContextID context);
		VAStatus (*vaCreateBuffer)(VADisplay dpy, VAContextID context, VABufferType type, unsigned int size, unsigned int numElements, void* data, VABufferID* bufId);
		VAStatus (*vaDestroyBuffer)(VADisplay dpy, VABufferID bufferId);
		VAStatus (*vaMapBuffer)(VADisplay dpy, VABufferID bufId, void** pbuf);
		VAStatus (*vaUnmapBuffer)(VADisplay dpy, VABufferID bufId);
		VAStatus (*vaBeginPicture)(VADisplay dpy, VAContextID context, VASurfaceID renderTarget);
		VAStatus (*vaRenderPicture)(VADisplay dpy, VAContextID context, VABufferID* buffers, int numBuffers);
		VAStatus (*vaEndPicture)(VADisplay dpy, VAContextID context);
		VAStatus (*vaSyncSurface)(VADisplay dpy, VASurfaceID renderTarget);
		int (*vaMaxNumImageFormats)(VADisplay dpy);
		VAStatus (*vaQueryImageFormats)(VADisplay dpy, VAImageFormat* formatList, int* numFormats);
		VAStatus (*vaCreateImage)(VADisplay dpy, VAImageFormat* format, int width, int height, VAImage* image);
		VAStatus (*vaDestroyImage)(VADisplay dpy, VAImageID image);
		VAStatus (*vaGetImage)(VADisplay dpy, VASurfaceID surface, int x, int y, unsigned int width, unsigned int height, VAImageID image);

		// libva-drm (Linux/BSD)
		VADisplay (*vaGetDisplayDRM)(int fd);
		// libva-win32 (Windows)
		VADisplay (*vaGetDisplayWin32)(const void* luid);
	};
} // namespace H264::VA
