#pragma once

namespace xyo {
namespace v8math {

// V8 の Math.* と同じ結果を返す（fdlibm 準拠）。
double acos(double x);
double asin(double x);
double atan(double x);
double atan2(double y, double x);
double sin(double x);
double cos(double x);
// Equivalent to sin(x) and cos(x) called separately, sharing the argument
// reduction and kernels. Used only when both values are actually needed.
void sincos(double x, double& sine, double& cosine);
double exp(double x);

}  // namespace v8math
}  // namespace xyo
