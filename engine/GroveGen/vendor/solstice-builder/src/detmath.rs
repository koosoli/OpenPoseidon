//! GROVE-INGAME-GEN determinism: the float functions the generator uses, computed by the pure-Rust `libm` crate
//! instead of the platform C runtime. MSVC's UCRT picks FMA/AVX code paths by CPU and Linux uses glibc, so
//! `f32::sin` and friends can differ in the last bit between machines; libm gives the same bits everywhere.
//! (+, -, *, /, sqrt, mul_add and rem_euclid are exact IEEE operations and need nothing.)
pub trait DetMath: Sized {
    fn d_sin(self) -> Self;
    fn d_cos(self) -> Self;
    fn d_sin_cos(self) -> (Self, Self);
    fn d_tan(self) -> Self;
    fn d_powf(self, e: Self) -> Self;
    fn d_exp(self) -> Self;
    fn d_exp2(self) -> Self;
    fn d_ln(self) -> Self;
    fn d_log2(self) -> Self;
    fn d_log10(self) -> Self;
    fn d_atan2(self, x: Self) -> Self;
    fn d_acos(self) -> Self;
    fn d_asin(self) -> Self;
    fn d_atan(self) -> Self;
    fn d_hypot(self, y: Self) -> Self;
    fn d_cbrt(self) -> Self;
    fn d_tanh(self) -> Self;
    fn d_sinh(self) -> Self;
    fn d_cosh(self) -> Self;
}

macro_rules! det_math {
    ($t:ty, $sin:ident, $cos:ident, $tan:ident, $pow:ident, $exp:ident, $exp2:ident, $ln:ident, $log2:ident,
     $log10:ident, $atan2:ident, $acos:ident, $asin:ident, $atan:ident, $hypot:ident, $cbrt:ident, $tanh:ident,
     $sinh:ident, $cosh:ident) => {
        impl DetMath for $t {
            #[inline] fn d_sin(self) -> Self { libm::$sin(self) }
            #[inline] fn d_cos(self) -> Self { libm::$cos(self) }
            #[inline] fn d_sin_cos(self) -> (Self, Self) { (libm::$sin(self), libm::$cos(self)) }
            #[inline] fn d_tan(self) -> Self { libm::$tan(self) }
            #[inline] fn d_powf(self, e: Self) -> Self { libm::$pow(self, e) }
            #[inline] fn d_exp(self) -> Self { libm::$exp(self) }
            #[inline] fn d_exp2(self) -> Self { libm::$exp2(self) }
            #[inline] fn d_ln(self) -> Self { libm::$ln(self) }
            #[inline] fn d_log2(self) -> Self { libm::$log2(self) }
            #[inline] fn d_log10(self) -> Self { libm::$log10(self) }
            #[inline] fn d_atan2(self, x: Self) -> Self { libm::$atan2(self, x) }
            #[inline] fn d_acos(self) -> Self { libm::$acos(self) }
            #[inline] fn d_asin(self) -> Self { libm::$asin(self) }
            #[inline] fn d_atan(self) -> Self { libm::$atan(self) }
            #[inline] fn d_hypot(self, y: Self) -> Self { libm::$hypot(self, y) }
            #[inline] fn d_cbrt(self) -> Self { libm::$cbrt(self) }
            #[inline] fn d_tanh(self) -> Self { libm::$tanh(self) }
            #[inline] fn d_sinh(self) -> Self { libm::$sinh(self) }
            #[inline] fn d_cosh(self) -> Self { libm::$cosh(self) }
        }
    };
}
det_math!(f32, sinf, cosf, tanf, powf, expf, exp2f, logf, log2f, log10f, atan2f, acosf, asinf, atanf, hypotf, cbrtf, tanhf,
          sinhf, coshf);
det_math!(f64, sin, cos, tan, pow, exp, exp2, log, log2, log10, atan2, acos, asin, atan, hypot, cbrt, tanh, sinh, cosh);
