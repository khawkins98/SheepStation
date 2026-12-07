#ifndef NS_NATIVE_DISPLAY_MODES_H
#define NS_NATIVE_DISPLAY_MODES_H

#include <stdint.h>
#include <stddef.h>

// Public driver output only: IDs never come from the Default Display catalogue.
struct NSNativeDisplayMode {
 uint32_t id, width, height, refresh, timing_format, timing, flags;
 uint16_t depth, row_bytes, pixel_size, pixel_type, components, component_bits;
 int16_t top, left, bottom, right, timing_error, video_error;
};

inline bool NSNativeDisplayModeUsable(const NSNativeDisplayMode &m)
{
 // Video.h's kModeValid/NotResize/RequiresPan and 'decl' timing format.
 // Safe/default are monitor preferences, not prerequisites for optional modes.
 // Reject placeholders even when their nominal VPBlock has plausible bounds.
 if (!m.id || (m.id & 0x80000000u) || m.width < 320 || m.height < 240 ||
     m.width > 2048 || m.height > 2048 || !m.refresh ||
     m.timing_error || m.video_error || m.timing_format != 0x6465636cu ||
     !(m.flags & 1u) || (m.flags & ((1u << 4) | (1u << 5))) ||
     m.top || m.left || m.bottom != m.height || m.right != m.width)
  return false;
 // Match only the native scanout layouts supported by SDL, including the
 // driver's indexed mode whose live CLUT is validated by the presenter.
 const bool rgb32 = m.depth == 130 && m.pixel_size == 32 && m.component_bits == 8;
 const bool rgb16 = m.depth == 129 && m.pixel_size == 16 && m.component_bits == 5;
 const bool direct = (rgb32 || rgb16) && m.pixel_type == 16 && m.components == 3;
 const bool indexed = m.depth == 128 && m.pixel_size == 8 && m.pixel_type == 0 &&
                      m.components == 1 && m.component_bits == 8;
 return (direct || indexed) && (m.row_bytes & 0x3fff) >= m.width * (m.pixel_size / 8);
}

// Rank metadata without pretending unqueried Timing/VP output is valid.
// This is exactly the full picker's stable ordering; validity remains separate.
inline bool NSNativeDisplayPrefer(const NSNativeDisplayMode &m, const NSNativeDisplayMode &p,
                                  int width, int height, uint32_t current_id)
{
 const bool fits=m.width<=width && m.height<=height;
 const bool prior_fits=p.width<=width && p.height<=height;
 if(fits!=prior_fits) return fits;
 const uint64_t area=uint64_t(m.width)*m.height, prior=uint64_t(p.width)*p.height;
 if(area!=prior) return fits ? area>prior : area<prior;
 if(p.id==current_id) return false;
 const auto delta=[](uint32_t r) { return r>(60u<<16)?r-(60u<<16):(60u<<16)-r; };
 return m.id==current_id || delta(m.refresh)<delta(p.refresh);
}

inline int NSNativeDisplayPick(const NSNativeDisplayMode *modes, size_t count,
                              int width, int height, uint32_t current_id)
{
 int pick=-1;
 for(size_t i=0;i<count;++i) {
  if(!NSNativeDisplayModeUsable(modes[i])) continue;
  if(pick<0 || NSNativeDisplayPrefer(modes[i],modes[pick],width,height,current_id)) pick=int(i);
 }
 return pick;
}

// A complete metadata catalogue is required before calling this selector. Each
// candidate's actual Timing and VPBlock are queried only when it could win. A
// rejection tries the next-ranked row; it never assumes flags/layout or caches
// validation across requests. Worst case queries every row, like the full path.
template<class Validate>
inline int NSNativeDisplayPickLazy(NSNativeDisplayMode *modes, size_t count,
                                  int width, int height, uint32_t current_id, Validate validate)
{
 if(count>128) return -1; // NativeDisplayStatus's complete-walk bound, not truncation.
 bool tried[128]={};
 for(size_t attempt=0;attempt<count;++attempt) {
  int pick=-1;
  for(size_t i=0;i<count;++i) {
   const auto &m=modes[i];
   if(tried[i] || !m.id || (m.id&0x80000000u) || !m.refresh || m.width<320 ||
      m.height<240 || m.width>2048 || m.height>2048 || m.depth<128 || m.depth>130) continue;
   if(pick<0 || NSNativeDisplayPrefer(m,modes[pick],width,height,current_id)) pick=int(i);
  }
  if(pick<0) return -1;
  tried[pick]=true;
  const auto metadata=modes[pick];
  validate(modes[pick]);
  const auto &m=modes[pick];
  // Ranking was established from the complete enumeration. A detail callback
  // cannot replace that row's identity/geometry/depth or silently choose anew.
  if(m.id!=metadata.id || m.width!=metadata.width || m.height!=metadata.height ||
     m.depth!=metadata.depth || m.refresh!=metadata.refresh) return -1;
  if(NSNativeDisplayModeUsable(m)) return pick;
 }
 return -1;
}
#endif
