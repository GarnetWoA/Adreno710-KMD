/* Shared CPU and A710 lookup layout. B,G,R input contributions to B,G,R in Q12 LUT indices. */
struct colour_tables {
   int32_t add[3][256][4];
   uint32_t out[3][4096];
};
