#ifndef T2MODEL_H
#define T2MODEL_H
/* Native replacement for the display-list block of a decompressed model part.
 * Stored at block 1 of each part CISet entry; the material stays at block 0.
 * No absolute pointers are stored: CCache may copy/move the decompressed block. */
typedef struct T2ModelPart {
    unsigned int packed_len;      /* packed command stream bytes, including the 0 terminator */
    unsigned int vtx_start;       /* first vertex index in the LOD vertex frame (informational) */
    unsigned int vtx_count;       /* number of frame vertices consumed by this part */
    int frame_rel;                /* byte offset from this descriptor to the top-level block-0 frame table */
    int vtx_rel;                  /* byte offset from the frame-table base to this part's first frame vertex */
} T2ModelPart;
#endif
