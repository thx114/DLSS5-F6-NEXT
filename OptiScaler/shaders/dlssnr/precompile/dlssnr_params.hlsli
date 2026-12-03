#ifdef VK_MODE
[[vk::binding(0, 0)]]
cbuffer Params : register(b0, space0)
#else
cbuffer Params : register(b0)
#endif
{
    uint  gMode;
    float gWhitePoint;
    uint  gWidth;
    uint  gHeight;
    float gTransferStrength;
    float gColourStrength;
    uint  gDebugView;
    float gMaxRatio;
    uint  gPassthrough;
    float gMvScaleX;     // motion vector units -> pixels of this dispatch
    float gMvScaleY;
    uint  gGuideWidth;   // the motion texture's valid region
    uint  gGuideHeight;
    uint  gCompareMode;  // 0 off, 1 side by side, 2 wipe
    float gCompareSplit; // where the wipe cuts, 0..1
    float gCompareZoom;  // side by side: 1 fits the frame, 2 fills the half
    uint  gCompareSwap;  // put the edited frame on the other side
    uint  gTransfer;     // 0 classic, 1 matched residual -- how a below-size model comes back
    float gDebugScale;   // what the debug views are scaled by, held still while the meter moves
    uint  gReversibleMode; // 0 knee, 1 Neutwo+composed, 2 Neutwo+replace, 3 hybrid+composed, 4 hybrid+replace,
                           // 5 HLG+composed, 6 PQ+composed, 7 linear+composed (ini only) -- see ProxyCurve
    uint  gApplyModel;     // 0 output the clean frame (pass still runs), 1 apply the model's edit
    uint  gUseGameExposure;// D3D12 source-1 only: 1 = read the game's live exposure in-shader (t4)
    float gExposurePreMul; // the residual modes' fixed scale; game exposure now uses gPreExposure and the Trim fields below
    uint  gSkinProtection; // 0 off, 1 classic CbCr, 2 faithful Oklab
    uint  gShowSkinMask;
    float gSkinDetail;
    float gSkinColour;
    float gEnvironmentDetail;
    float gEnvironmentColour;
    float gReplaceDetailStrength; // Replace modes only: how much native high-frequency detail is
                                   // restored below 100% model resolution. 0 = current behaviour.
    float gModelWorkScale; // Set from C++, not inferred from gSource's bound size -- SGSR1's
                           // pre-resolve enlarge (DX12) makes that read native once it succeeds,
                           // even though the model itself ran small. 1.0 = not reduced.
    float gPreExposure;
    uint  gExposureSourceWidth;
    uint  gExposureSourceHeight;
    uint  gMeterCopiesExposure; // meter mode: 1 courier the game's exposure, 0 average every tile pixel
    float gExposureTrim;
    uint  gUseExposureWhitePoint; // 1 = automatic exposure, read in-shader (t4 on D3D12, the motion slot on Vulkan)
    uint  gExposureTrimAnchorCount;
    uint  gExposureTrimPreview;
    float gExposureTrimAnchorExposure0;
    float gExposureTrimAnchorTrim0;
    float gExposureTrimAnchorExposure1;
    float gExposureTrimAnchorTrim1;
    float gExposureTrimAnchorExposure2;
    float gExposureTrimAnchorTrim2;
    float gExposureTrimAnchorExposure3;
    float gExposureTrimAnchorTrim3;
    float gExposureTrimAnchorExposure4;
    float gExposureTrimAnchorTrim4;
    float gExposureTrimAnchorExposure5;
    float gExposureTrimAnchorTrim5;
    float gExposureTrimAnchorExposure6;
    float gExposureTrimAnchorTrim6;
    float gExposureTrimAnchorExposure7;
    float gExposureTrimAnchorTrim7;
    float gAutoExposureShadowProtection;
    // How much of a multipass boundary's raw answer to take, versus staying at this pass's own
    // proxy. 1.0 = today's behaviour. See DlssNrConstants::PassFeedback for the full comment.
    float gPassFeedback;
    // Multiplies the base white point read from the live exposure sample. Automatic following the game's exposure binds
    // the game's texture and puts the learned calibration here (DlssNr_FollowGame.h). 0 (unset) and 1 are the identity.
    float gExposureBaseScale;
    // Colour encoding override where the game's frame is read and written: 3 gamma 2.2, 4 PQ, anything else none.
    // See DlssNrConstants::InputEncoding.
    uint  gInputEncoding;
    // Resolve only: gOriginal is the game's own texture (still in gInputEncoding), not the encode's kept copy.
    uint  gOriginalIsGameColour;
    uint gLookMode;
    float gLookStrength;
    float gLookBrighten;
    float gLookDarken;
    float gLookColour;
    float gLookHue;
    float gLookShadows;
    float gLookMidtones;
    float gLookHighlights;
    float gLookMaxBrighten;
    float gLookMaxDarken;
    float gLookMaxColour;
    float gLookTone;
    float gLookDetail;
    float gLookDetailRadius;
    float gLookHalo;
    float gLookHaloBrightSide;
    uint gLayerLookFlags; // mode 14: UI mask at t4 and optional interpass feedback
    uint gDepthBaseX, gDepthBaseY, gDepthWidth, gDepthHeight;
    float gDepthPhaseX, gDepthPhaseY;
    uint gDepthInverted;
    float gSurfaceTolerance;
    uint gMotionBaseX, gMotionBaseY;
    float gMotionPhaseX, gMotionPhaseY;
    float gSceneMotionTolerance;
    float gSceneRasterOffsetUvX, gSceneRasterOffsetUvY;
#ifndef DLSSNR_SCENE_HISTORY
    float gSkinTargetR, gSkinTargetG, gSkinTargetB, gSkinTargetRange;
    uint gSkinTargetRgb2, gSkinTargetRgb3, gSkinTargetRgb4;
#endif
};

