// Single source of truth for ReconstructV2 rejection/decision reasons, colors and labels.
// Included by both dlssnr_reconstruct_v2.hlsl and DlssNr_Menu.cpp.
NR_V2_REASON(1,  Reset,      150,   0,   0, "切镜／重置",       "Scene cut or reset")
NR_V2_REASON(2,  Bounds,     255,  30,  30, "越界／出屏",       "Outside screen")
NR_V2_REASON(3,  Motion,     180, 120, 255, "无效运动矢量",     "Invalid motion vector")
NR_V2_REASON(4,  Depth,      255, 130,   0, "深度平面拒绝",     "Depth plane disocclusion")
NR_V2_REASON(5,  RawColor,     0, 225, 225, "原画颜色失配",     "Raw colour mismatch")
NR_V2_REASON(6,  Hud,        255, 200,  40, "静态界面保护",     "Static HUD protection")
NR_V2_REASON(7,  MotionJump, 245,   0, 190, "运动突变降权",     "Motion discontinuity")
NR_V2_REASON(8,  AntiLag,    255, 235,   0, "双历史防拖影触发", "Dual-history anti-lag")
NR_V2_REASON(9,  Accepted,    30, 230,  85, "时域已锁稳",       "Temporal history locked")
NR_V2_REASON(10, CatmullRom,   0, 255, 180, "锐利重投影锁稳",   "Sharp Catmull-Rom lock")
