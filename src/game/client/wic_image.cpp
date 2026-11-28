#include "wic_image.h"

#ifdef _WIN32

#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <cmath>

bool WicImageToRgba(const unsigned char *pData, size_t Size, std::vector<uint8_t> &vOut, int &Width, int &Height)
{
	IWICImagingFactory *pFactory = nullptr;
	IStream *pStream = nullptr;
	IWICBitmapDecoder *pDecoder = nullptr;
	IWICBitmapFrameDecode *pFrame = nullptr;
	IWICFormatConverter *pConv = nullptr;
	bool Ok = false;

	do
	{
		if(FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void **)&pFactory)))
			break;
		// SHCreateMemStream references pData directly; it must stay valid during decode.
		pStream = SHCreateMemStream(pData, (UINT)Size);
		if(!pStream)
			break;
		if(FAILED(pFactory->CreateDecoderFromStream(pStream, nullptr, WICDecodeMetadataCacheOnLoad, &pDecoder)))
			break;
		if(FAILED(pDecoder->GetFrame(0, &pFrame)))
			break;
		UINT W = 0, H = 0;
		if(FAILED(pFrame->GetSize(&W, &H)) || W == 0 || H == 0)
			break;
		if(FAILED(pFactory->CreateFormatConverter(&pConv)))
			break;
		if(FAILED(pConv->Initialize(pFrame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut)))
			break;
		vOut.resize((size_t)W * H * 4);
		if(FAILED(pConv->CopyPixels(nullptr, W * 4, (UINT)vOut.size(), vOut.data())))
			break;
		// Round-corner cutout with anti-aliased edges.
		{
			const float Radius = 14.0f;
			const size_t Pitch = (size_t)W * 4;
			for(UINT y = 0; y < H; y++)
			{
				for(UINT x = 0; x < W; x++)
				{
					// Center of the nearest corner circle
					float cx = (x < Radius) ? Radius : ((x > (float)W - Radius) ? (float)W - Radius : (float)x);
					float cy = (y < Radius) ? Radius : ((y > (float)H - Radius) ? (float)H - Radius : (float)y);
					float dx = (float)x - cx;
					float dy = (float)y - cy;
					float dist = sqrtf(dx * dx + dy * dy);
					uint8_t &Alpha = vOut[(size_t)y * Pitch + (size_t)x * 4 + 3];
					// Pixels fully inside the rounded shape keep alpha; outside are cut;
					// a 1px band at the edge fades alpha for anti-aliasing.
					if(dist >= Radius)
						Alpha = 0;
					else if(dist > Radius - 1.0f)
						Alpha = (uint8_t)(Alpha * (Radius - dist));
				}
			}
		}
		Width = (int)W;
		Height = (int)H;
		Ok = true;
	} while(false);

	if(pConv)
		pConv->Release();
	if(pFrame)
		pFrame->Release();
	if(pDecoder)
		pDecoder->Release();
	if(pStream)
		pStream->Release();
	if(pFactory)
		pFactory->Release();
	if(!Ok)
		vOut.clear();
	return Ok;
}

#else

bool WicImageToRgba(const unsigned char *pData, size_t Size, std::vector<uint8_t> &vOut, int &Width, int &Height)
{
	(void)pData; (void)Size; (void)vOut; (void)Width; (void)Height;
	return false;
}

#endif
