#pragma once

#include "GimiPlan.h"
#include <bit>
#include <cmath>
#include <cstdint>

namespace gimi::detail
{
// The single float32 arithmetic definition used by both Load-time constants and
// runtime expressions. Upstream eagerly evaluates both operands of && and ||.
inline bool Unary(ExprOp op, float& value) noexcept
{
    switch (op)
    {
    case ExprOp::Positive: return true;
    case ExprOp::Negate: value = -value; return true;
    case ExprOp::Not: value = !value; return true;
    default: return false;
    }
}
inline bool Binary(ExprOp op, float& lhs, float rhs) noexcept
{
    switch (op)
    {
    case ExprOp::ShiftLeft: case ExprOp::ShiftRight: case ExprOp::BitAnd: case ExprOp::BitXor: case ExprOp::BitOr:
    {
        // XXMI converts float VALUES numerically to signed 32-bit integers.
        // Refuse undefined conversions/counts; never reinterpret float bits.
        if (!std::isfinite(lhs) || !std::isfinite(rhs) || double(lhs) < -2147483648.0 || double(lhs) >= 2147483648.0 ||
            double(rhs) < -2147483648.0 || double(rhs) >= 2147483648.0) return false;
        const auto a = static_cast<std::int32_t>(lhs), b = static_cast<std::int32_t>(rhs);
        std::int32_t result = 0;
        if (op == ExprOp::ShiftLeft || op == ExprOp::ShiftRight)
        {
            if (b < 0 || b >= 32) return false;
            result = op == ExprOp::ShiftLeft ? std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(a) << b) : a >> b;
        }
        else result = op == ExprOp::BitAnd ? a & b : op == ExprOp::BitXor ? a ^ b : a | b;
        lhs = static_cast<float>(result); break;
    }
    case ExprOp::Add: lhs += rhs; break;
    case ExprOp::Subtract: lhs -= rhs; break;
    case ExprOp::Multiply: lhs *= rhs; break;
    case ExprOp::Divide: lhs /= rhs; break;
    case ExprOp::FloorDivide: lhs = std::floor(lhs / rhs); break;
    case ExprOp::Modulo: lhs = std::fmod(lhs, rhs); break;
    case ExprOp::Power: lhs = std::pow(lhs, rhs); break;
    case ExprOp::Equal: lhs = lhs == rhs; break;
    case ExprOp::NotEqual: lhs = lhs != rhs; break;
    // Upstream ===/!== compare filter VALUE bits, not resource pointers.
    // In particular, a known-null resource (-0) differs from bound/no-match (+0).
    case ExprOp::Identical: lhs = std::bit_cast<std::uint32_t>(lhs) == std::bit_cast<std::uint32_t>(rhs); break;
    case ExprOp::NotIdentical: lhs = std::bit_cast<std::uint32_t>(lhs) != std::bit_cast<std::uint32_t>(rhs); break;
    case ExprOp::Less: lhs = lhs < rhs; break;
    case ExprOp::LessEqual: lhs = lhs <= rhs; break;
    case ExprOp::Greater: lhs = lhs > rhs; break;
    case ExprOp::GreaterEqual: lhs = lhs >= rhs; break;
    case ExprOp::And: lhs = lhs && rhs; break;
    case ExprOp::Or: lhs = lhs || rhs; break;
    default: return false;
    }
    return true;
}
} // namespace gimi::detail
