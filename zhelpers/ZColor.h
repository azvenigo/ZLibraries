//////////////////////////////////////////////////////////////////////////////////////////////////
// ZColor: packed color representations and the arithmetic over them: conversion between color spaces, and
// compositing one color onto another.
//
// Three packings are used:
//   ARGB   32 bits, 8 per channel
//   AHSV   32 bits, 2 for alpha and 10 each for hue/saturation/value. Hue is 0-1023 mapped over 0-360
//          degrees, saturation and value 0-1023 over 0-1. The extra precision matters because
//          round-tripping
//          RGB through 8-bit HSV loses visibly more.
//   YCbCr  not packed, passed as separate bytes. BT.709 coefficients.
//////////////////////////////////////////////////////////////////////////////////////////////////
#pragma once
#include <cmath>

// 32 bit ARGB
// 8 bits each
#define ARGB_A(col) (((col) >> 24) & 0xFF)
#define ARGB_R(col) (((col) >> 16) & 0xFF)
#define ARGB_G(col) (((col) >> 8) & 0xFF)
#define ARGB_B(col) ((col) & 0xFF)
#define ARGB(nA, nR, nG, nB) (((uint32_t)(nA)<<24)|((uint32_t)(nR)<<16)|((uint32_t)(nG)<<8)|(uint32_t)(nB))
#define TO_ARGB(nCol, nA, nR, nG, nB) { nA = ARGB_A(nCol); nR = ARGB_R(nCol); nG = ARGB_G(nCol); nB = ARGB_B(nCol); }

// 32 bit AHSV
// 2 bits for alpha 10 bits for H S and V
// AAHHHHHHHHHHSSSSSSSSSSVVVVVVVVVV
#define AHSV_A(nCol)  (nCol >> 30)
#define AHSV_H(nCol) ((nCol&0x3FF00000)>>20)
#define AHSV_S(nCol) ((nCol&0x000FFC00)>>10)
#define AHSV_V(nCol)  (nCol&0x000003FF)
#define AHSV(nA, nH, nS, nV) (\
(((uint32_t)nA) << 30)|\
(((uint32_t)nH) << 20)|\
(((uint32_t)nS) << 10)|(nV)\
)



#define TO_AHSV(nCol, nA, nH, nS, nV) { nA = AHSV_A(nCol); nH = AHSV_H(nCol) ; nS = AHSV_S(nCol); nV = AHSV_V(nCol); }

namespace COL
{
    ////////////////////////////////////////////////////////////////////////////////////////////
    // Color space conversion
    //
    // Each pair comes in two shapes: an out-parameter form with loose channels, and a packed form that
    // wraps it, taking and returning a single uint32_t.

    // BT.709: https://en.wikipedia.org/wiki/YCbCr
    inline void YCbCr_To_RGB(uint8_t Y, uint8_t Cb, uint8_t Cr, uint8_t& R, uint8_t& G, uint8_t& B)
    {
        float fY =  ((float)Y) /255.0f;
        float fCb = (((float)Cb) - 127.0f)/255.0f;
        float fCr = (((float)Cr) - 127.0f)/255.0f;

        float fR = fY + 1.5748f * fCr;
        float fG = fY - 0.1873f * fCb - 0.4681f * fCr;
        float fB = fY + 1.8556f * fCb;

        R = (uint8_t)(fR * 255.0f);
        G = (uint8_t)(fG * 255.0f);
        B = (uint8_t)(fB * 255.0f);
    }

    inline void RGB_To_YCbCr(uint8_t R, uint8_t G, uint8_t B, uint8_t& Y, uint8_t& Cb, uint8_t& Cr)
    {
        float fR = ((float)R) / 255.0f;
        float fG = ((float)G) / 255.0f;
        float fB = ((float)B) / 255.0f;

        float fY = 0.2126f * fR + 0.7152f * fG + 0.0722f * fB;
        float fCb = -0.1146f * fR - 0.3854f * fG + 0.5f * fB;
        float fCr = 0.5f * fR - 0.4552f * fG - 0.0458f * fB;

        Y = (uint8_t)(fY * 255.0f);
        Cb = (uint8_t)((fCb+0.5f) * 255.0f);
        Cr = (uint8_t)((fCr+0.5f) * 255.0f);
    }

#define FMIN2(x, y)     std::min<float>(x, y)
#define FMIN3(x, y, z)  std::min<float>( std::min<float>(x, y), z)
#define FMAX2(x, y)     std::max<float>(x, y)
#define FMAX3(x, y, z)  std::max<float>( std::max<float>(x, y), z)

    inline void ARGB_To_AHSV(uint8_t A, uint8_t R, uint8_t G, uint8_t B, uint8_t& outA, uint32_t& outH, uint32_t& outS, uint32_t& outV)
    {
        float fR = (float)R;
        float fG = (float)G;
        float fB = (float)B;

        float fMin = FMIN3(fR, fG, fB);
        float fMax = FMAX3(fR, fG, fB);
        float fDelta = fMax - fMin;

        float fH = 0;
        float fS;
        float fV = fMax;


        if (fMax == 0.0)
            fS = 0;
        else
            fS = fDelta / fV;

        if (fS != 0.0)
        {
            if (fR == fV)
                fH = (fG - fB) / fDelta;
            else if (fG == fV)
                fH = 2.0f + (fB - fR) / fDelta;
            else
                fH = 4.0f + (fR - fG) / fDelta;

            fH *= 60.0f;
            if (fH < 0.0f)
                fH += 360.0f;
        }

        outA = A;
        outH = (uint32_t)(fH * 1023.0f / 360.0f);     // scaled to 10 bits
        outS = (uint32_t)(fS * 1023.0f);             // scaled to 10 bits
        outV = (uint32_t)(fV * 1023.0f / 255.0f);     // scaled to 10 bits
    }

    inline void AHSV_To_ARGB(uint8_t A, uint32_t H, uint32_t S, uint32_t V, uint8_t& outA, uint8_t& outR, uint8_t& outG, uint8_t& outB)
    {
        float fR = 0;
        float fG = 0;
        float fB = 0;

        float fV = (float)V / 1023.0f;    // scaled down from 10 bits to 0-1

        if (S == 0)
        {
            fR = fV;
            fG = fV;
            fB = fV;
        }
        else
        {
            float fH = ((float)H) * 360.0f / 1023.0f;     // scaled down from 10 bits to 0-360
            float fS = ((float)S) / 1023.0f;             // scaled down from 10 bits to 0-1

            if (fH == 360.0f)
                fH = 0;
            else
                fH /= 60.0f;

            int i = (int)std::trunc(fH);
            float fF = fH - (float)i;

            float fP = fV * (1.0f - fS);
            float fQ = fV * (1.0f - (fS * fF));
            float fT = fV * (1.0f - (fS * (1.0f - fF)));

            switch (i)
            {
            case 0:
                fR = fV;
                fG = fT;
                fB = fP;
                break;
            case 1:
                fR = fQ;
                fG = fV;
                fB = fP;
                break;
            case 2:
                fR = fP;
                fG = fV;
                fB = fT;
                break;
            case 3:
                fR = fP;
                fG = fQ;
                fB = fV;
                break;
            case 4:
                fR = fT;
                fG = fP;
                fB = fV;
                break;
            default:
                fR = fV;
                fG = fP;
                fB = fQ;
                break;
            }
        }

        outA = A;

        outR = (uint8_t)(fR * 255.0);
        outG = (uint8_t)(fG * 255.0);
        outB = (uint8_t)(fB * 255.0);
    }


    inline uint32_t ARGB_To_AHSV(uint8_t A, uint8_t R, uint8_t G, uint8_t B)
    {
        uint8_t a;
        uint32_t h;
        uint32_t s;
        uint32_t v;
        ARGB_To_AHSV(A, R, G, B, a, h, s, v);
        return AHSV(a, h, s, v);
    }

    inline uint32_t AHSV_To_ARGB(uint8_t A, uint32_t H, uint32_t S, uint32_t V)
    {
        uint8_t a;
        uint8_t r;
        uint8_t g;
        uint8_t b;
        AHSV_To_ARGB(A, H, S, V, a, r, g, b);
        return ARGB(a, r, g, b);
    }

    inline uint32_t ARGB_To_AHSV(uint32_t argb)
    {
        return ARGB_To_AHSV((uint32_t)ARGB_A(argb), (uint32_t)ARGB_R(argb), (uint32_t)ARGB_G(argb), (uint32_t)ARGB_B(argb));
    }

    inline uint32_t AHSV_To_ARGB(uint32_t ahsv)
    {
        return AHSV_To_ARGB(AHSV_A(ahsv), AHSV_H(ahsv), AHSV_S(ahsv), AHSV_V(ahsv));
    }


    ////////////////////////////////////////////////////////////////////////////////////////////
    // Compositing
    //
    // Four ways to lay nCol1 over nCol2 by nBlend (0-255). They differ in the alpha channel of the result:
    //
    //   Col1Alpha   keeps nCol1's alpha
    //   Col2Alpha   keeps nCol2's alpha, for painting into a buffer whose coverage must not change
    //   AddAlpha    alphas accumulate and clamp at 255. Integer math throughout.
    //   BlendAlpha  true source-over with un-premultiplied division, for when both inputs are partly
    //               transparent. Uses floats.
    //
    // AddAlpha and BlendAlpha multiply nBlend by nCol1's alpha; the other two do not.



    inline uint32_t AlphaBlend_Col1Alpha(uint32_t nCol1, uint32_t nCol2, uint32_t nBlend)
    {
        uint32_t nInverseAlpha = 255 - nBlend;
        // Keep the alpha of nCol1
        return ARGB(
            ARGB_A(nCol1),
            ((ARGB_R(nCol1) * nBlend + ARGB_R(nCol2) * nInverseAlpha) + 128) >> 8,
            ((ARGB_G(nCol1) * nBlend + ARGB_G(nCol2) * nInverseAlpha) + 128) >> 8,
            ((ARGB_B(nCol1) * nBlend + ARGB_B(nCol2) * nInverseAlpha) + 128) >> 8
        );
    }
    inline uint32_t AlphaBlend_Col2Alpha(uint32_t nCol1, uint32_t nCol2, uint32_t nBlend)
    {
        uint32_t nInverseAlpha = 255 - nBlend;
        // Keep the alpha of nCol2
        return ARGB(
            ARGB_A(nCol2),
            ((ARGB_R(nCol1) * nBlend + ARGB_R(nCol2) * nInverseAlpha) + 128) >> 8,
            ((ARGB_G(nCol1) * nBlend + ARGB_G(nCol2) * nInverseAlpha) + 128) >> 8,
            ((ARGB_B(nCol1) * nBlend + ARGB_B(nCol2) * nInverseAlpha) + 128) >> 8
        );
    }
    inline uint32_t AlphaBlend_AddAlpha(uint32_t nCol1, uint32_t nCol2, uint32_t nBlend)
    {
        nBlend = (nBlend * ARGB_A(nCol1)) >> 8;

        uint32_t nInverseAlpha = 255 - nBlend;
        uint32_t bgAlpha = (nInverseAlpha * ARGB_A(nCol2)) >> 8;

        uint32_t nFinalA = nBlend + bgAlpha;
        nFinalA = (nFinalA > 0x000000ff) ? 0x000000ff : nFinalA;

        // Mask out nCol2's components without a branch if its alpha is zero
        uint32_t mask = (ARGB_A(nCol2) != 0) ? 0xFFFFFFFF : 0x00000000;

        return ARGB(
            nFinalA,
            ((ARGB_R(nCol1) * nBlend + (ARGB_R(nCol2) & mask) * nInverseAlpha) + 128) >> 8,
            ((ARGB_G(nCol1) * nBlend + (ARGB_G(nCol2) & mask) * nInverseAlpha) + 128) >> 8,
            ((ARGB_B(nCol1) * nBlend + (ARGB_B(nCol2) & mask) * nInverseAlpha) + 128) >> 8
        );
    }

    inline uint32_t AlphaBlend_BlendAlpha(uint32_t nCol1, uint32_t nCol2, uint32_t nBlend)
    {
        float alphaSrc = (float)(nBlend * ARGB_A(nCol1)) / 65025.0f;
        float alphaDst = (float)ARGB_A(nCol2) / 255.0f;
        float alphaResult = alphaSrc + alphaDst * (1 - alphaSrc);
        if (alphaResult == 0.0f)
            return 0;

        uint8_t aResult = static_cast<uint8_t>(alphaResult * 255);
        uint8_t rResult = static_cast<uint8_t>(
            ((float)ARGB_R(nCol1) * alphaSrc + (float)ARGB_R(nCol2) * alphaDst * (1 - alphaSrc)) / alphaResult
            );
        uint8_t gResult = static_cast<uint8_t>(
            ((float)ARGB_G(nCol1) * alphaSrc + (float)ARGB_G(nCol2) * alphaDst * (1 - alphaSrc)) / alphaResult
            );
        uint8_t bResult = static_cast<uint8_t>(
            ((float)ARGB_B(nCol1) * alphaSrc + (float)ARGB_B(nCol2) * alphaDst * (1 - alphaSrc)) / alphaResult
            );

        return ARGB(aResult, rResult, gResult, bResult);
    }

    // Per-channel addition, alpha included, without clamping: a sum over 255 wraps. Only safe where the
    // inputs are known not to overflow.
    inline uint32_t AddColors(uint32_t nCol1, uint32_t nCol2)
    {
        return ARGB(
            (uint8_t)(((ARGB_A(nCol1) + ARGB_A(nCol2)))),
            (uint8_t)(((ARGB_R(nCol1) + ARGB_R(nCol2)))),
            (uint8_t)(((ARGB_G(nCol1) + ARGB_G(nCol2)))),
            (uint8_t)(((ARGB_B(nCol1) + ARGB_B(nCol2))))
        );

    }
};
