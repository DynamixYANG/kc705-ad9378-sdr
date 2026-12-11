// 39-tap halfband, M = 10 non-zero coefficient pairs, designed by iteratively reweighted least squares
// (fpga/scripts/design_halfband.py). Passband 0..0.2 fs_in: ripple 0.006 dB; stopband 0.3..0.5 fs_in:
// -68.8 dB (with 18-bit coefficients). Centre tap 0.5 = 65536, scale 2^17.
// h[c +- (2k-1)] = hb_g(k), k = 1..10, c = 19.
localparam integer HB_M = 10;
localparam integer HB_N = 4 * HB_M - 1;
function automatic signed [17:0] hb_g(input integer k);
  case (k)
    1: hb_g = 18'sd41436;
    2: hb_g = -18'sd13071;
    3: hb_g = 18'sd7014;
    4: hb_g = -18'sd4221;
    5: hb_g = 18'sd2593;
    6: hb_g = -18'sd1558;
    7: hb_g = 18'sd888;
    8: hb_g = -18'sd465;
    9: hb_g = 18'sd214;
    10: hb_g = -18'sd84;
    default: hb_g = 18'sd0;
  endcase
endfunction
