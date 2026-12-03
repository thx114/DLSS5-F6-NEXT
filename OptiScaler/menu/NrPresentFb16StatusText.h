#pragma once

#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

#include <shaders/dlssnr/DlssNr_ZzzFinishedResidual.h>

namespace DlssNr::PresentFb16
{
inline constexpr bool PreviewChoices[] = {true, true, false, false, false, true, true, false};

inline constexpr const char* DifferenceText(bool english) noexcept
{
    return english ? "Same-source corrected vs. fresh NR before final writeback: the largest absolute SDR RGB channel difference, multiplied by display gain. Black is zero; white is clipped at 1/gain. This is not a rejection map, blend weight, or the displayed image."
                   : "比较最终回写前同一源帧的修正 NR 与当前 NR：取 SDR RGB 三通道的最大绝对差，再乘显示增益。黑色为零，差值达到 1/增益即显示为白色。这不是拒绝图、混合权重或最终显示画面。";
}

inline constexpr const char* StatusText(ZzzFinishedResidual::Status status, bool english) noexcept
{
    using ZzzFinishedResidual::Status;
    switch (status)
    {
    case Status::CurrentOnly:
        return english ? "Present FB16: current-frame NR only; no FB16 history submitted."
                       : "呈现 FB16：仅使用当前帧 NR；未提交 FB16 历史。";
    case Status::Seeded:
        return english ? "Present FB16: seed submitted; waiting for adjacent history."
                       : "呈现 FB16：已提交种子；等待相邻历史。";
    case Status::Reprojected:
        return english ? "Present FB16: history correction submitted; GPU completion unverified. Pixel acceptance is unknown."
                       : "呈现 FB16：已提交历史修正；未验证 GPU 完成。尚未知哪些像素接受了修正。";
    case Status::UnsupportedFormat:
        return english ? "Present FB16: unsupported color format; current-frame NR only."
                       : "呈现 FB16：不支持当前颜色格式；仅使用当前帧 NR。";
    case Status::Off:
        return english ? "Present FB16: waiting to seed; no eligible submission observed."
                       : "呈现 FB16：待播种；尚未观测到符合条件的提交。";
    }
    return english ? "Present FB16: status unavailable." : "呈现 FB16：状态不可用。";
}

inline constexpr const char* PresentReasonText(ZzzFinishedResidual::PresentReason reason, bool english) noexcept
{
    using ZzzFinishedResidual::PresentReason;
    switch (reason)
    {
    case PresentReason::SourceUnavailable:
        return english ? "Latest source: no new successful SR receipt." : "最近源帧：未收到新的成功超分凭证。";
    case PresentReason::Preparation:
        return english ? "Latest source: waiting for stable NR input preparation." : "最近源帧：等待 NR 输入准备稳定。";
    case PresentReason::InputUnavailable:
        return english ? "Latest source: no matching ready input or endpoint." : "最近源帧：缺少已就绪的同源输入或端点。";
    case PresentReason::Format:
        return english ? "Latest source: unsupported presentation color or extent." : "最近源帧：不支持当前呈现颜色或尺寸。";
    case PresentReason::BaseIncomplete:
        return english ? "Latest source: complete current NR output unavailable." : "最近源帧：未得到完整的当前帧 NR 输出。";
    case PresentReason::PictureGuideUnavailable:
        return english ? "Latest source: picture flow or guide unavailable." : "最近源帧：呈现光流或引导不可用。";
    case PresentReason::BucketUnavailable:
        return english ? "Latest source: FB16 resources or dispatch unavailable." : "最近源帧：FB16 资源或录制不可用。";
    case PresentReason::SubmissionFailed:
        return english ? "Latest source: FB16 submission not confirmed." : "最近源帧：FB16 提交未获确认。";
    case PresentReason::SeedOnly:
        return StatusText(ZzzFinishedResidual::Status::Seeded, english);
    case PresentReason::HistorySubmitted:
        return StatusText(ZzzFinishedResidual::Status::Reprojected, english);
    case PresentReason::Unobserved:
        return StatusText(ZzzFinishedResidual::Status::Off, english);
    }
    return StatusText(ZzzFinishedResidual::Status::Off, english);
}
}
