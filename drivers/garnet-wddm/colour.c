/* Included by vidpn.c. D.pages serializes updates with both copies. */
#define ONE 65536
struct colour {
   struct colour_tables tables;
   int active, v2;
   int input[3][256], matrix[3][4]; /* RGB, Q16 */
};

/* IEEE binary32 to Q16, round nearest. No kernel FP operations. */
static int fixed(const float *f, int *out)
{
   uint32_t u;
   memcpy(&u, f, 4);
   int shift = 134 - (int)((u >> 23) & 255);
   if (shift < 3) return 0;
   int x = shift > 24 ? 0 : (int)(((u & 0x7fffff) + 0x800000 + (1u << (shift-1))) >> shift);
   *out = u >> 31 ? -x : x;
   return 1;
}
static int rgb(const D3DDDI_DXGI_RGB *v, unsigned c)
{
   int x = 0;
   fixed(c==0 ? &v->Red : c==1 ? &v->Green : &v->Blue, &x);
   return x;
}
static int valid_values(const void *p, size_t count, int lo, int hi)
{
   for (size_t j=0; j<count; j++) {
      int x;
      if (!fixed((const float *)((const uint8_t *)p + j*4), &x) || x<lo || x>hi) return 0;
   }
   return 1;
}
static int valid_ramp(const D3DKMDT_GAMMA_RAMP *g)
{
   const D3DKMDT_COLORSPACE_TRANSFORM_MATRIX_V2 *v=g->Data.pMatrixV2;
   switch (g->Type) {
   case D3DDDI_GAMMARAMP_UNINITIALIZED:
   case D3DDDI_GAMMARAMP_DEFAULT: return 1; /* identity: nothing of it is read */
   case D3DDDI_GAMMARAMP_RGB256x3x16: return g->Data.pRaw && g->DataSize==sizeof(*g->Data.pRgb256x3x16);
   case D3DDDI_GAMMARAMP_DXGI_1: return g->Data.pRaw && g->DataSize==sizeof(*g->Data.pDxgi1) && valid_values(g->Data.pRaw, 1027*3, -8*ONE, 8*ONE);
   case D3DDDI_GAMMARAMP_MATRIX_3x4:
      return g->Data.pRaw && g->DataSize==sizeof(*g->Data.p3x4) && valid_values(g->Data.pRaw,13,-4*ONE,4*ONE) &&
             valid_values(g->Data.p3x4->LookupTable1D,4096*3,0,ONE);
   case D3DDDI_GAMMARAMP_MATRIX_V2:
      return v && g->DataSize==sizeof(*v) && (unsigned)v->StageControlLookupTable1DDegamma<=2 &&
         (unsigned)v->StageControlColorMatrix3x3<=2 && (unsigned)v->StageControlLookupTable1DRegamma<=2 &&
         (v->StageControlLookupTable1DDegamma!=1 || valid_values(v->LookupTable1DDegamma,4096*3,0,ONE)) &&
         (v->StageControlColorMatrix3x3!=1 || valid_values(v->ColorMatrix3x3,9,-4*ONE,4*ONE)) &&
         (v->StageControlLookupTable1DRegamma!=1 || valid_values(v->LookupTable1DRegamma,4096*3,0,ONE));
   default: return 0;
   }
}
static int sample(const D3DDDI_DXGI_RGB *lut, int last, int i, unsigned c)
{
   int j=i*last/255, r=i*last%255;
   int a=rgb(lut+j,c);
   return r ? a + (rgb(lut+j+1,c)-a)*r/255 : a;
}
static int clamp_index(int x) { return x<0 ? 0 : x>4095 ? 4095 : x; }
static unsigned byte_value(int x) { return x<0 ? 0 : x>ONE ? 255 : (x*255+ONE/2)/ONE; }
static unsigned channel(const struct colour_tables *t, int b, int g, int r, int c)
{
   int x=t->add[0][b][c]+t->add[1][g][c]+t->add[2][r][c];
   return t->out[c][clamp_index(x>>12)];
}
static void colour_blit(const struct colour_tables *t, const struct dp_fb *fb, const uint8_t *src, unsigned pitch
#ifdef GW_SCALED
   , const struct dp_scale *scale /* NULL = native; t NULL = no transform */
#endif
   )
{
   for (unsigned y=0;y<fb->height;y++) {
      const uint32_t *s=(const uint32_t *)(src+y*pitch);
      uint32_t *d=(uint32_t *)(fb->map+y*fb->pitch);
      /* The source is uncached: read it in wide pieces, not pixel by pixel. */
      for (unsigned x=0;x<fb->width;x+=32) {
         uint32_t part[32];
         unsigned n=fb->width-x<32 ? fb->width-x : 32;
#ifdef GW_SCALED
         if (scale) dp_scale_part(scale,src,x,y,n,part);
         else
#endif
         memcpy(part,s+x,n*4);
#ifdef GW_SCALED
         if (t)
#endif
         for (unsigned k=0;k<n;k++) {
            uint32_t p=part[k];
            int b=p&255, g=p>>8&255, r=p>>16&255;
            part[k]=(p&0xff000000) | channel(t,b,g,r,0) | channel(t,b,g,r,1)<<8 | channel(t,b,g,r,2)<<16;
         }
         memcpy(d+x,part,n*4);
      }
   }
}
static void compile_colour(struct colour *s, const D3DKMDT_GAMMA_RAMP *g)
{
   const D3DKMDT_COLORSPACE_TRANSFORM_MATRIX_V2 *v=g->Type==D3DDDI_GAMMARAMP_MATRIX_V2 ? g->Data.pMatrixV2 : NULL;
   const D3DKMDT_3x4_COLORSPACE_TRANSFORM *m=g->Type==D3DDDI_GAMMARAMP_MATRIX_3x4 ? g->Data.p3x4 : NULL;
   struct colour_tables *t=&s->tables;
   int scale=ONE;
   if (m) fixed(&m->ScalarMultiplier,&scale);
   s->active=0;
   for (unsigned c=0;c<3;c++) {
      if (!v || !s->v2 || v->StageControlColorMatrix3x3) {
         for (unsigned k=0;k<4;k++) {
            int a=c==k ? ONE : 0;
            if (m) fixed(&m->ColorMatrix3x4[c][k],&a);
            if (v && v->StageControlColorMatrix3x3==1 && k<3) fixed(&v->ColorMatrix3x3[c][k],&a);
            s->matrix[c][k]=(int)((int64_t)a*scale/ONE);
         }
      }
      if (!v || !s->v2 || v->StageControlLookupTable1DRegamma) {
         const D3DDDI_DXGI_RGB *lut=m ? m->LookupTable1D : v && v->StageControlLookupTable1DRegamma==1 ? v->LookupTable1DRegamma : NULL;
         for (int j=0;j<4096;j++) t->out[2-c][j]=lut ? byte_value(rgb(lut+j,c)) : (j*255+2047)/4095;
      }
      if (!v || !s->v2 || v->StageControlLookupTable1DDegamma) {
         for (int j=0;j<256;j++) {
            int a=(j*ONE+127)/255;
            if (v && v->StageControlLookupTable1DDegamma==1) a=sample(v->LookupTable1DDegamma,4095,j,c);
            if (g->Type==D3DDDI_GAMMARAMP_RGB256x3x16) {
               const D3DDDI_GAMMA_RAMP_RGB256x3x16 *l=g->Data.pRgb256x3x16;
               int u=c==0 ? l->Red[j] : c==1 ? l->Green[j] : l->Blue[j];
               a=((u+128)/257*ONE+127)/255;
            }
            if (g->Type==D3DDDI_GAMMARAMP_DXGI_1) {
               const D3DDDI_GAMMA_RAMP_DXGI_1 *d=g->Data.pDxgi1;
               int x=(int)((int64_t)sample(d->GammaCurve,1024,j,c)*rgb(&d->Scale,c)/ONE)+rgb(&d->Offset,c);
               a=(byte_value(x)*ONE+127)/255;
            }
            s->input[c][j]=a;
         }
      }
   }
   s->v2=v!=NULL;
   for (int c=0;c<3;c++) {
      for (int k=0;k<3;k++) {
         int a=s->matrix[c][k];
         if (k!=c && a) s->active=1;
         for (int j=0;j<256;j++) {
            int64_t val=(int64_t)a*s->input[k][j];
            if (!k) val+=(int64_t)s->matrix[c][3]*ONE;
            t->add[2-k][j][2-c]=(int32_t)(val*4095/(1<<20)) + (!k ? 2048 : 0);
         }
      }
      for (int j=0;j<256;j++) if (channel(t,j,j,j,2-c)!=(unsigned)j) s->active=1;
   }
}
