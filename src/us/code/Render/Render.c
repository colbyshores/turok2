/* From AbuN64/ragewars-decomp (Turok: Rage Wars): src/func_80268CE0_de.c, func_80268CE0_de.
 * The same code in Turok 2; symbols renamed to Turok 2's by tools/import_ref.py. */

#include "rw/abu_types.h"
#include "gfx.h"
#include "globals/render.h"
#include "t2native.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "t2model.h"

void Render_SetCombineMode(u32 mode) {
 if (gCurrentCombineMode != mode) {
  gCurrentCombineMode = mode;
  T2R_SetCombineModeId((int) mode);
 }
}

/* Render_SetRenderMode, Render_DrawShadowQuad and Render_SetupMaterial, one source file: the
 * file's .rodata opens at 0x800A52B8 with Render_SetRenderMode's jump table, and
 * Render_SetupMaterial's pool (2^31 floats for float-to-unsigned and three jump
 * tables) follows at 0x800A5334, 4 past an 8-byte boundary, which it only
 * reaches as a continuation of that pool. Render_DrawShadowQuad sits between the two
 * in .text, so it is in the file too. Render_DrawShadowQuad and Render_SetupMaterial are the
 * Rage Wars imports. */
/* Render_DrawShadowQuad: from AbuN64/ragewars-decomp (Turok: Rage Wars), src/func_80268CE0_de.c, func_8026992C_de. */
/* Render_SetupMaterial: after AbuN64/ragewars-decomp (Turok: Rage Wars), src/RENDER_3/80268160_12.CPP, func_80269A80_de, with Turok 2's layouts. */
#include "common.h"
#include "gbi_t2.h"
#include "globals/game.h"
#include "globals/engine.h"
#include "structs/light.h"
#include "protos/cache.h"
#include "structs/batch.h"

#include "structs/texture.h"
void Texture_InvalidateCache(void);

/* Switches the RDP render mode; returns 0 when it was already active. */
s32 Render_SetRenderMode(u32 mode) {
    if (gCurrentRenderMode == mode) {
        return 0;
    }
    gCurrentRenderMode = mode;
    switch (mode) {
    case 0:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0xC1849D8));
        } else {
            T2R_SetRenderModeCase((int) mode, (0xC184A50));
        }
        break;
    case 1:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x1049D8));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104A50));
        }
        break;
    case 2:
        T2R_SetRenderModeCase((int) mode, (0xC184A50));
        break;
    case 3:
        T2R_SetRenderModeCase((int) mode, (0xC184B50));
        break;
    case 4:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104DD8));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104E50));
        }
        break;
    case 5:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x1041F8));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x1041F0));
        }
        break;
    case 6:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x113078));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x113078));
        }
        break;
    case 7:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112E10));
        break;
    case 8:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112478));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112478));
        }
        break;
    case 9:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112438));
        break;
    case 10:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112078));
        } else {
            T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112230));
        }
        break;
    case 11:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x112038));
        break;
    case 12:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0x5045D8));
        } else {
            T2R_SetRenderModeCase((int) mode, (0x4045D0));
        }
        break;
    case 13:
        T2R_SetRenderModeCase((int) mode, (0x504B50));
        break;
    case 14:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0x5049D8));
        } else {
            T2R_SetRenderModeCase((int) mode, (0x504A50));
        }
        break;
    case 15:
        T2R_SetRenderModeCase((int) mode, (0x504E50));
        break;
    case 16:
        T2R_SetRenderModeCase((int) mode, (0x504B53));
        break;
    case 17:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0x553078));
        } else {
            T2R_SetRenderModeCase((int) mode, (0x553078));
        }
        break;
    case 18:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0x553048));
        } else {
            T2R_SetRenderModeCase((int) mode, (0xF0A7008));
        }
        break;
    case 19:
        T2R_SetRenderModeCase((int) mode, (0x504340));
        break;
    case 20:
        T2R_SetRenderModeCase((int) mode, (0));
        break;
    case 21:
        T2R_SetRenderModeCase((int) mode, (0x504240));
        break;
    case 22:
        T2R_SetRenderModeCase((int) mode, (0xFA54040));
        break;
    case 23:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104B50));
        break;
    case 24:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104E50));
        break;
    case 25:
        T2R_SetRenderModeCase((int) mode, (0xC184240));
        break;
    case 26:
        T2R_SetRenderModeCase((int) mode, (0xC184340));
        break;
    case 27:
        T2R_SetRenderModeCase((int) mode, (0xF0A4000));
        break;
    case 28:
        if (gRenderAntiAlias) {
            T2R_SetRenderModeCase((int) mode, (0x507048));
        } else {
            T2R_SetRenderModeCase((int) mode, (0x507040));
        }
        break;
    case 29:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeShadeA | 0x104F50));
        break;
    case 30:
        T2R_SetRenderModeCase((int) mode, (gFogRenderModeFogA | 0x104F50));
        break;
    }
    return 1;
}

s32 Render_SetRenderModeId(s32 id) {
    /* Port-only helper (not in the HEAD matched-C file). Render_SetRenderMode has no
     * default case: an id > 30 would set gCurrentRenderMode to the invalid id, stage
     * no native case, and return 1 as if applied. Reject the whole invalid range. */
    if (id < 0 || id > 30) return 0;
    gCurrentRenderMode = -1;
    return Render_SetRenderMode((u32) id);
}


/* Draws a 16x16 intensity texture (gShadowTexture) with `matrix` and the display
 * list for `pass`, white at `alpha`; then forces the next render and combine
 * modes to be set again. */
void Render_DrawShadowQuad(void *matrix, s32 pass, u32 alpha) {
    T2R_DrawShadowQuad(matrix, (int) pass, (int) alpha);
    gCurrentRenderMode = -1;
    gCurrentCombineMode = -1;
    Texture_InvalidateCache();
}

/* Scene colour mode: 0 none; otherwise an environment colour (and, for 6, a prim alpha). */

extern void *Texture_Request(s32 *texture);
extern void Texture_GetInfo(void *node, TextureInfo *info);
extern void Texture_Load(s32 *, void *, s32, s32, s32, s32, s32, s32, s32);

/* Sets up the RDP for drawing with `mat`: its texture frame `pass` (or the
 * animated one when negative), colours, combiner, render and geometry modes.
 * Returns 0 when the material is invisible or its texture is not loaded. */
s32 Render_SetupMaterial(void *material, s32 pass) {
    return T2R_SetupMaterial(material, (int) pass);
}

extern void Texture_InvalidateCache();

void Render_BeginDeferredAlpha(void) {
    Texture_InvalidateCache();
    T2R_BeginDeferredAlpha();
}

#include "protos/iset.h"
#include "structs/gbi.h"

/* A vertex as the morph frames store it. */

/* A morph frame: a vertex count and the vertices. */
typedef struct MorphFrame {
    /* 0x00 */ s32 unk0;
    /* 0x04 */ s32 count;
    /* 0x08 */ Vtx_tn verts[1];
} MorphFrame;

/* Blends the morph frames around time t into the output frame: t wraps into [0, frames - 2), and
 * the two frames either side of it are mixed, positions in 16.16 and normals in 8.8 fixed point. */
void Model_BlendMorphFrames(void *resource, f32 t, void *unused) { /* Render_DrawModelMorph passes a third argument */
    MorphFrame *frames[2];
    s32 counts[2];
    Vtx_tn *verts[2];
    void *anim;
    MorphFrame *outFrame;
    Vtx_tn *out;
    s32 outCount;
    s32 *state;
    s32 numFrames;
    s32 i;
    s32 j;
    f32 frac;
    s32 n1;
    s32 n0;
    s32 p1;
    s32 p0;

    state = CISet__GetBlock(resource, 3);
    state[0] = gFrameCount;
    anim = CISet__GetBlock(resource, 0);
    numFrames = *(s32 *)anim;
    if (numFrames < 3) {
        return;
    }
    outFrame = CISet__GetBlock(anim, gEvenOdd);
    out = outFrame->verts;
    outCount = outFrame->count;
    while (t < 0.0f) {
        t += numFrames - 2;
    }
    while (t >= numFrames - 2) {
        t -= numFrames - 2;
    }
    frac = t - (s32)t;
    ((f32 *)state)[1] = t;
    n1 = frac * 256.0f;
    n0 = 0x100 - n1;
    p1 = frac * 65536.0f;
    p0 = 0x10000 - p1;
    for (i = 0; i < 2; i++) {
        frames[i] = CISet__GetBlock(anim, ((s32)t + i) % (numFrames - 2) + 2);
        counts[i] = frames[i]->count;
        verts[i] = frames[i]->verts;
    }
    if (counts[0] != outCount || counts[1] != outCount) {
        return;
    }
    for (j = 0; j < outCount; j++) {
        Vtx_tn *a = &verts[0][j];
        Vtx_tn *b = &verts[1][j];

        out[j].ob[0] = (a->ob[0] * p0 + b->ob[0] * p1) >> 16;
        out[j].ob[1] = (a->ob[1] * p0 + b->ob[1] * p1) >> 16;
        out[j].ob[2] = (a->ob[2] * p0 + b->ob[2] * p1) >> 16;
        out[j].n[0] = (a->n[0] * n0 + b->n[0] * n1) >> 8;
        out[j].n[1] = (a->n[1] * n0 + b->n[1] * n1) >> 8;
        out[j].n[2] = (a->n[2] * n0 + b->n[2] * n1) >> 8;
    }
}

#include "structs/table.h"
/* F3DEX2 triangle word: three vertex indices, each times 2 (libultra's __gsSP1Triangle_w1). */
#define TRI_WORD(a, b, c) (((((a) * 2) & 0xFF) << 16) | ((((b) * 2) & 0xFF) << 8) | (((c) * 2) & 0xFF))
/* Bytes of an offset table of n entries: the count, n offsets and the next free offset, 8-aligned. */
#define TABLE_SIZE(n) (((n) * 4 + 0xF) & ~7)

s32 ProPackDecompress(void ***handle, s32 arg1);
void Material_Unpack(void *dst, void *material);
void *func_0029E460(void *dst, const void *src, u32 n); /* memcpy */

/* Sets an offset table's entry count and the offset where the next entry starts. */
static __inline__ void TableSet(s32 *tbl, s32 count, s32 end) {
    OffsetTable *t = (OffsetTable *)tbl;
    t->count = count;
    t->offsets[count] = end;
}

/* Appends an entry to an offset table: bumps its count and records where the next entry starts. */
static __inline__ s32 TableAppend(s32 *tbl, s32 count, s32 end) {
    count++;
    TableSet(tbl, count, end);
    return count;
}

/* Builds the drawable form of a packed model resource. Its entries are offset tables (a count,
 * then the offset of each entry and of the end): the vertex frames, a block copied as is, the
 * levels of detail (each a table of parts: a material and a packed command stream) and, with
 * withExtra, three more blocks copied as is. The packed commands are expanded into a display list:
 * 0x80 one or two triangles (5-bit vertex indices), 0x20 a vertex load from the matching frame,
 * 0x40 a matrix load from segment 1, 0x60 a moveword. withTerminator adds a -1 terminator entry. */
void Model_Decompress(s32 unused, void ***handle, s32 withExtra, s32 withTerminator) {
    s32 vtxSize, dataSize, extra3Size, extra4Size, extra5Size, frameSize;
    s32 lodCount, lodOff, vtxCounter;
    void *extra3, *extra4, *extra5, *data, *src, *part;
    s32 *lods, *lodTbl, *parts, *partTbl, *vtxTbl, *frames, *frameTbl, *dst, *outPart;
    u8 *base, *p;
    Vtx_t *vtxBase;
    void **block;
    s32 vtxCount, count, size, i, frame, j, partCount, n, off, partOff, partSize;
    u32 packedLen;
    T2ModelPart *desc;

    if (ProPackDecompress(handle, 1) == 0) return;
    count = 6;
    if (withExtra == 0) { count = 3; if (withTerminator != 0) count = 4; }
    size = TABLE_SIZE(count);
    src = **handle;
    frames = CISet__GetBlockAndSize(src, 0, &vtxSize);
    vtxCount = *frames;
    size += vtxSize;
    data = CISet__GetBlockAndSize(src, 1, &dataSize);
    size += dataSize;
    lods = CISet__GetBlock(src, 2);
    lodCount = *lods;
    size += TABLE_SIZE(lodCount);
    for (i = 0; i < lodCount; i++) {
        parts = CISet__GetBlock(lods, i);
        partCount = *parts;
        size += TABLE_SIZE(partCount);
        for (j = 0; j < partCount; j++) {
            part = CISet__GetBlock(parts, j);
            packedLen = T2Model_PackedLength((const u8 *) CISet__GetBlock(part, 1));
            size += 0x30 + ((s32) sizeof(T2ModelPart) + 7) / 8 * 8 + ((s32) packedLen + 7) / 8 * 8;
        }
    }
    if (withTerminator != 0) size += 8;
    if (withExtra != 0) {
        extra3 = CISet__GetBlockAndSize(src, 3, &extra3Size); size += extra3Size;
        extra4 = CISet__GetBlockAndSize(src, 4, &extra4Size); size += extra4Size;
        extra5 = CISet__GetBlockAndSize(src, 5, &extra5Size); size += extra5Size;
    }
    block = CCache__AllocateMemoryForDecompression(0, handle, size);
    if (block != NULL) {
        off = TABLE_SIZE(count);
        dst = *block;
        base = (u8 *) dst;
        n = TABLE_SIZE(vtxCount);
        vtxTbl = (s32 *) ((u8 *) dst + off);
        TableSet(dst, 0, off);
        TableSet(vtxTbl, 0, n);
        frameTbl = vtxTbl;
        for (frame = 0; frame < vtxCount;) {
            CUSet__Transpose(CISet__GetBlockAndSize(frames, frame, &frameSize), base + off + n, 0);
            n += frameSize;
            frame = TableAppend(frameTbl, frame, n);
        }
        TableSet(dst, 1, off += n);
        func_0029E460(base + off, data, dataSize);
        lodOff = TABLE_SIZE(lodCount);
        TableSet(dst, 2, off += dataSize);
        lodTbl = (s32 *) (base + off);
        TableSet(lodTbl, 0, lodOff);
        for (i = 0; i < lodCount;) {
            parts = CISet__GetBlock(lods, i);
            vtxCounter = 0;
            partCount = *parts;
            partTbl = (s32 *) (base + off + lodOff);
            partOff = TABLE_SIZE(partCount);
            TableSet(partTbl, 0, partOff);
            vtxBase = (Vtx_t *) ((u8 *) CISet__GetBlock(frameTbl, i) + 8);
            for (j = 0; j < partCount;) {
                part = CISet__GetBlock(parts, j);
                partSize = 0x10;
                outPart = (s32 *) (base + off + lodOff + partOff);
                TableSet(outPart, 0, partSize);
                Material_Unpack((u8 *) outPart + partSize, CISet__GetBlock(part, 0));
                partSize = 0x30;
                TableSet(outPart, 1, partSize);
                p = (u8 *) CISet__GetBlock(part, 1);
                packedLen = T2Model_PackedLength(p);
                desc = (T2ModelPart *) ((u8 *) outPart + partSize);
                desc->packed_len = packedLen;
                desc->vtx_start = (unsigned int) vtxCounter;
                desc->vtx_count = T2Model_PackedVertexCount(p);
                desc->frame_rel = (int) ((u8 *) vtxTbl - (u8 *) desc);
                desc->vtx_rel = (int) ((u8 *) &vtxBase[vtxCounter] - (u8 *) vtxTbl);
                memcpy((u8 *) (desc + 1), p, packedLen);
                vtxCounter += (s32) desc->vtx_count;
                partSize = 0x30 + ((s32) sizeof(T2ModelPart) + 7) / 8 * 8 + ((s32) packedLen + 7) / 8 * 8;
                partOff += partSize;
                TableSet(outPart, 2, partSize);
                j = TableAppend(partTbl, j, partOff);
            }
            lodOff += partOff;
            i = TableAppend(lodTbl, i, lodOff);
        }
        TableSet(dst, 3, off += lodOff);
        if (withTerminator != 0) {
            s32 *e = (s32 *) (base + off);
            e[0] = -1; e[1] = 0;
            TableSet(dst, 4, off);
        }
        if (withExtra != 0) {
            func_0029E460(base + off, extra3, extra3Size);
            TableSet(dst, 4, off += extra3Size);
            func_0029E460(base + off, extra4, extra4Size);
            TableSet(dst, 5, off += extra4Size);
            func_0029E460(base + off, extra5, extra5Size);
            TableSet(dst, 6, off += extra5Size);
        }
    }
    CCache__DeallocAndReplaceCompressedData(0, handle, block);
}

#include "structs/frame.h"
#include "protos/game.h"

/* Draws one level of detail of a model resource when the frame's command buffer still has 3000
 * commands free: loads the matrix (or sets it as segment 1), sets segment 2 to the given texture
 * base or the model's own, loads an optional two-light block, then emits the display list of each
 * of the level's parts whose material Render_SetupMaterial accepts for the pass. */
void Render_DrawModel(void **resource, void *matrix, s32 segment, char *lights, void *textures, s32 lod, s32 pass) {
    T2R_DrawModel(resource, matrix, (int) segment, lights, textures, (int) lod, (int) pass);
}

#include "structs/model.h"
#include "globals/batch.h"
#ifdef TARGET_PORT
int T2Port_LegacyBatchKey(void); /* port/game/t2debug.c */
#endif


/* Returns the node keyed key in the tree under n, or the node a new key would hang from. */
static __inline__ SortNode *find_node(SortNode *n, u32 key) {
    SortNode *parent = NULL;

    while (n != NULL) {
        if (n->key == key) {
            return n;
        }
        parent = n;
        if (key < n->key) {
            n = n->left;
        } else {
            n = n->right;
        }
    }
    return parent;
}

/* Flushes the batched model: files each part of its level of detail under its material key into
 * the opaque or the translucent (flags 0x700) sort tree, allocating a node when the key is new,
 * and appends one draw item per queued instance to the node's list; then empties the queue. */
void Render_FlushModelBatch(void) {
    void *header;
    s32 *parts;
    s32 count;
    s32 i;
    s32 j;
    void *part;
    Material *material;
    u32 key;
    SortNode *parent;
    SortNode *node;
    void *list;
    DrawItem *item;
    CModelInstance *inst;

    if (sBatchInstanceCount != 0) {
        header = *sBatchResource;
        for (j = 0; j < sBatchInstanceCount; j++) {
            inst = &sBatchInstances[j];
            if (inst->m_pTextures == NULL) {
                inst->m_pTextures = CISet__GetBlock(header, 0);
            }
        }
        parts = CISet__GetBlock(CISet__GetBlock(header, 2), sBatchLod);
        count = *parts;
        for (i = 0; i < count; i++) {
            part = CISet__GetBlock(parts, i);
            material = CISet__GetBlock(part, 0);
            /* byte 3 of the pass word: its low byte on the N64 (a symbol of its own at 0x800D8E13 before) */
#ifdef TARGET_PORT
            /* the low byte on the host too; T2_LEGACY_BATCHKEY=1 (port/game/t2debug.c) keeps the old
             * read of byte 3 (the high byte on a little-endian host), as before round 26 */
            key = (material->id << 8) | (T2Port_LegacyBatchKey() ? ((u8 *)&sBatchPass)[3] : (u8) sBatchPass);
#else
            key = (material->id << 8) | ((u8 *)&sBatchPass)[3];
#endif
            if (material->flags & 0x700) {
                parent = find_node(sTranslucentSortRoot, key);
            } else {
                parent = find_node(sOpaqueSortRoot, key);
            }
            if (parent != NULL && parent->key == key) {
                node = parent;
            } else {
                if (sSortNodeCount == 100) {
                    break;
                }
                node = &sSortNodes[sSortNodeCount++];
                node->key = key;
                node->material = material;
                node->tail = NULL;
                node->head = NULL;
                if (material->flags & 0x700) {
                    if (parent != NULL) {
                        if (node->key < parent->key) {
                            parent->left = node;
                            node->right = NULL;
                            node->left = NULL;
                            node->next = parent;
                            node->prev = parent->prev;
                            if (parent->prev != NULL) {
                                parent->prev->next = node;
                            }
                            parent->prev = node;
                            if (sTranslucentSortFirst == parent) {
                                sTranslucentSortFirst = node;
                            }
                        } else {
                            parent->right = node;
                            node->right = NULL;
                            node->left = NULL;
                            node->next = parent->next;
                            if (parent->next != NULL) {
                                parent->next->prev = node;
                            }
                            node->prev = parent;
                            parent->next = node;
                        }
                    } else {
                        sTranslucentSortRoot = node;
                        sTranslucentSortFirst = node;
                        node->right = NULL;
                        node->left = NULL;
                        node->next = NULL;
                        node->prev = NULL;
                    }
                } else {
                    if (parent != NULL) {
                        if (node->key < parent->key) {
                            parent->left = node;
                            node->right = NULL;
                            node->left = NULL;
                            node->next = parent;
                            node->prev = parent->prev;
                            if (parent->prev != NULL) {
                                parent->prev->next = node;
                            }
                            parent->prev = node;
                            if (sOpaqueSortFirst == parent) {
                                sOpaqueSortFirst = node;
                            }
                        } else {
                            parent->right = node;
                            node->right = NULL;
                            node->left = NULL;
                            node->next = parent->next;
                            if (parent->next != NULL) {
                                parent->next->prev = node;
                            }
                            node->prev = parent;
                            parent->next = node;
                        }
                    } else {
                        sOpaqueSortRoot = node;
                        sOpaqueSortFirst = node;
                        node->right = NULL;
                        node->left = NULL;
                        node->next = NULL;
                        node->prev = NULL;
                    }
                }
            }
            list = CISet__GetBlock(part, 1);
            for (j = 0; j < sBatchInstanceCount; j++) {
                inst = &sBatchInstances[j];
                if (sDrawItemCount != 500) {
                    item = &sDrawItems[sDrawItemCount++];
                    item->list = list;
                    item->matrix = inst->m_pMatrix;
                    item->lights = inst->m_pLights;
                    item->textures = inst->m_pTextures;
                    item->scaleS = material->scaleS;
                    item->scaleT = material->scaleT;
                    item->segment = inst->m_Segment;
                    item->next = NULL;
                    if (node->tail != NULL) {
                        node->tail->next = item;
                    } else {
                        node->head = item;
                    }
                    node->tail = item;
                }
            }
        }
        sBatchInstanceCount = 0;
    }
}

/* Emits the batched draws: the opaque nodes in key order (those whose material is flagged 0x4000
 * set aside and drawn afterwards with their alpha as primitive colour, after Render_BeginDeferredAlpha), then
 * the translucent ones. Each item loads its lights, its matrix (or segment 1) and its textures as
 * segment 2, sets the texture scale when it changes, and calls the part's display list. */
void Render_DrawBatches(void) {
    SortNode *node;
    SortNode *deferred;
    SortNode *next;
    DrawItem *item;

    node = sOpaqueSortFirst;
    deferred = NULL;
    if (getenv("T2_NOTRANS") != NULL) { /* debug: skip translucent pass below */ }
    if (node != NULL) {
        do {
            item = node->head;
            if (item != NULL && Render_SetupMaterial(node->material, node->pass)) {
                do {
                    T2R_StagePart(item->list, item->matrix, (int) item->segment, item->lights, item->textures,
                                  (int) item->scaleS, (int) item->scaleT, (int) node->pass);
                    item = item->next;
                } while (item != NULL);
                if (node->material->flags & 0x4000) {
                    next = node->next;
                    node->next = deferred;
                    deferred = node;
                    node = next;
                } else {
                    node = node->next;
                }
            } else {
                node = node->next;
            }
        } while (node != NULL);
    }
    if (deferred != NULL) {
        node = deferred;
        Render_BeginDeferredAlpha();
        do {
            item = node->head;
            if (item != NULL) {
                T2R_SetPrimColor(0, 0, 0, 0, node->material->env[3]);
                do {
                    T2R_StagePart(item->list, item->matrix, (int) item->segment, item->lights, item->textures,
                                  (int) item->scaleS, (int) item->scaleT, (int) node->pass);
                    item = item->next;
                } while (item != NULL);
            }
            node = node->next;
        } while (node != NULL);
        T2R_EndDeferredAlpha();
    }
    node = getenv("T2_NOTRANS") ? NULL : sTranslucentSortFirst;
    if (node != NULL) {
        do {
            item = node->head;
            if (item != NULL && Render_SetupMaterial(node->material, node->pass)) {
                if (getenv("T2_DEBUG_TRANS")) { extern int T2R_DebugCombine(void), T2R_DebugRender(void); Material *mm=node->material; fprintf(stderr, "TRANS flags=%x tex=%d pass=%d comb=%d rend=%d prim=%d,%d,%d,%d env=%d,%d,%d,%d scale=%u,%u items=%d\n", mm->flags, mm->texture, node->pass, T2R_DebugCombine(), T2R_DebugRender(), mm->prim[0],mm->prim[1],mm->prim[2],mm->prim[3], mm->env[0],mm->env[1],mm->env[2],mm->env[3], mm->scaleS, mm->scaleT, node->head?1:0); }
                do {
                    T2R_StagePart(item->list, item->matrix, (int) item->segment, item->lights, item->textures,
                                  (int) item->scaleS, (int) item->scaleT, (int) node->pass);
                    item = item->next;
                } while (item != NULL);
            }
            node = node->next;
        } while (node != NULL);
    }
}

/* Draws one level of detail of a model resource flat-shaded in the primitive colour with the given
 * alpha, when the frame's command buffer still has 3000 commands free: loads the matrix (or sets it
 * as segment 1), loads an optional two-light block, sets segment 2 to the given texture base or the
 * model's own, sets up the combiner and render state, then emits every part's display list. The
 * cached render state gCurrentCombineMode/gCurrentRenderMode is invalidated before and after. */
void Render_DrawModelFlat(u8 alpha, void **resource, void *matrix, s32 segment, char *lights, void *textures, s32 lod) {
    T2R_DrawModelFlat((int) alpha, resource, matrix, (int) segment, lights, textures, (int) lod);
}

#include "globals/scene.h"

/* Draws one level of detail of a model resource with the shared material gScene_m_Geom, when the
 * frame's command buffer still has 3000 commands free and Render_SetupMaterial accepts the material for
 * the pass: sets the render mode, selects blend 2, loads the matrix (or sets it as segment 1),
 * loads an optional two-light block, registers the resource, sets segment 2 to the given texture
 * base or the model's own and emits each part's display list. */
void Render_DrawModelShared(void **resource, void *matrix, s32 segment, char *lights, void *textures, s32 lod, s32 pass) {
    T2R_DrawModelShared(resource, matrix, (int) segment, lights, textures, (int) lod, (int) pass);
}

#include "m2c_macros.h"

void Model_DecompressCallback(sptr arg0, sptr arg1) {
    Model_Decompress(arg0, arg1, 0, 0);
}

void Model_DecompressCallbackTerminated(sptr arg0, sptr arg1) {
    Model_Decompress(arg0, arg1, 0, 1);
}

void Model_DecompressCallbackExtra(sptr arg0, sptr arg1) {
    Model_Decompress(arg0, arg1, 1, 0);
}

typedef struct {
    /* 0x00 */ s32 id;
    /* 0x04 */ f32 value;
} Param;

void Model_AdvanceMorph(sptr *arg0, f32 arg1) { /* the handle holds a pointer: s32 truncated it on the host */
    f32 temp_f0;
    sptr temp_s0;
    Param *temp_v0;

    temp_s0 = *arg0;
    temp_v0 = CISet__GetBlock(temp_s0, 3);
    if (temp_v0->id != gFrameCount) {
        temp_f0 = temp_v0->value + arg1;
        temp_v0->value = temp_f0;
        Model_BlendMorphFrames(temp_s0, temp_f0, temp_v0);
    }
}
void Render_InvalidateModeCache(void);

void Render_SetupFog(void) {
    Render_InvalidateModeCache();
    if (gFogEnabled) {
        gFogGeometryMode = 0x10000;
        gFogRenderModeFogA = 0xC4000000;
        gFogRenderModeShadeA = 0xC8000000;
    } else {
        gFogGeometryMode = 0;
        gFogRenderModeFogA = 0x0C080000;
        gFogRenderModeShadeA = 0x0C080000;
    }
}

void Render_InvalidateModeCache(void) {
    gCurrentRenderMode = -1;
    gCurrentCombineMode = -1;
}

void Render_ResetBatches(void) {
    sBatchResource = NULL;
    sBatchInstanceCount = 0;
    sSortNodeCount = 0;
    sDrawItemCount = 0;
    sBatchResourceCount = 0;
    sOpaqueSortFirst = NULL;
    sOpaqueSortRoot = NULL;
    sTranslucentSortFirst = NULL;
    sTranslucentSortRoot = NULL;
}
void Render_FlushBatches(void);

void Render_FlushBatches(void) {
    sptr temp_s0;
    s32 var_s1;
    Render_FlushModelBatch();
    var_s1 = 0;
    Render_DrawBatches();
    if (sBatchResourceCount > 0) {
        do {
            temp_s0 = (sptr) sBatchResources[var_s1];
            CCache__LockForDisplayList(0, temp_s0);
            CCache__Unlock(0, temp_s0);
            var_s1 += 1;
        } while (var_s1 < sBatchResourceCount);
    }
}

/* Queues an instance of one level of detail of a model resource. A different model, level or
 * pass, or a full queue, first flushes the batch (Render_FlushModelBatch) and registers the model, unless
 * 256 models are already registered. */
void Render_QueueModelInstance(void **resource, void *matrix, s32 segment, void *lights, void *textures, s32 lod, s32 pass) {
    s32 *parts;
    CModelInstance *inst;

    parts = CISet__GetBlock(*resource, 2);
    if (lod < 0 || lod >= *parts) {
        return;
    }
    if (sBatchResource != resource || sBatchLod != lod || sBatchPass != pass || sBatchInstanceCount == 0x20) {
        Render_FlushModelBatch();
        if (sBatchResourceCount == 0x100) {
            return;
        }
        CCache__TouchAndLock(0, resource);
        sBatchResources[sBatchResourceCount++] = resource;
    }
    sBatchResource = resource;
    sBatchLod = lod;
    sBatchPass = pass;
    inst = &sBatchInstances[sBatchInstanceCount++];
    inst->m_pMatrix = matrix;
    inst->m_Segment = segment;
    inst->m_pLights = lights;
    inst->m_pTextures = textures;
}

#include "globals/strings.h"

/* Loads the model resource for key through its 0x18-byte header, then queues an instance of one
 * level of detail of it with the model's own textures, as a loaded matrix (see Render_QueueModelInstance), and
 * releases both. */
void Render_QueueModelByKey(sptr key, void *matrix, void *lights, s32 lod, s32 pass) {
    void **header;
    void **resource;
    s32 *parts;
    s32 size;
    sptr dataKey;
    CModelInstance *inst;
    s32 n;

    header = CCache__Request(0, key, 0x18, 0, 0, 0, sRenderCacheDesc_SimpObjectIndex, 1);
    if (header == 0) {
        return;
    }
    dataKey = CISet__GetROMAddressAndSize(*header, key, 1, &size);
    resource = CCache__Request(0, dataKey, size, 0, 0, Model_DecompressCallbackTerminated, sRenderCacheDesc_Geometry, 1);
    if (resource != 0) {
        parts = CISet__GetBlock(*resource, 2);
        if (lod >= 0 && lod < *parts) {
            if (sBatchResource != resource || sBatchLod != lod || sBatchPass != pass || sBatchInstanceCount == 0x20) {
                Render_FlushModelBatch();
                if (sBatchResourceCount == 0x100) {
                    goto done;
                }
                CCache__TouchAndLock(0, resource);
                sBatchResources[sBatchResourceCount] = resource;
                sBatchResourceCount += 1;
            }
            sBatchResource = resource;
            sBatchLod = lod;
            sBatchPass = pass;
            n = sBatchInstanceCount;
            inst = &sBatchInstances[n++];
            sBatchInstanceCount = n;
            inst->m_pMatrix = matrix;
            inst->m_Segment = 0;
            inst->m_pLights = lights;
            inst->m_pTextures = 0;
        }
    done:
        CCache__Unlock(0, resource);
    }
    CCache__Unlock(0, header);
}

void Render_QueueModelByResource(sptr res, sptr arg1, sptr arg2, s32 index, s32 arg4) {
    s32 size;
    sptr file;
    sptr handle;
    CModelInstance *e;
    s32 *count;
    s32 n;

    file = CCache__Request(0, res, 0x18, 0, 0, 0, sRenderCacheDesc_SimpObjectIndex, 0);
    if (file != 0) {
        /* the cache entries hold host pointers: read them pointer-wide (--high-memory) */
        handle = CCache__Request(0, CISet__GetROMAddressAndSize(*(s32 **) file, res, 1, &size), size, 0, 0,
                               Model_DecompressCallbackTerminated, sRenderCacheDesc_Geometry, 0);
        if (handle != 0) {
            count = CISet__GetBlock(*(void **) handle, 2);
            if (index >= 0 && index < *count) {
                if (sBatchResource != (void **) handle || sBatchLod != index || sBatchPass != arg4 || sBatchInstanceCount == 32) {
                    Render_FlushModelBatch();
                    if (sBatchResourceCount == 256) {
                        goto done;
                    }
                    CCache__TouchAndLock(0, handle);
                    sBatchResources[sBatchResourceCount] = (void **) handle;
                    sBatchResourceCount++;
                }
                n = sBatchInstanceCount;
                sBatchResource = (void **) handle;
                sBatchLod = index;
                sBatchPass = arg4;
                e = &sBatchInstances[n++];
                sBatchInstanceCount = n;
                e->m_pMatrix = (void *)arg1;
                e->m_Segment = 0;
                e->m_pLights = (void *)arg2;
                e->m_pTextures = 0;
            }
        done:
            CCache__Unlock(0, handle);
        }
        CCache__Unlock(0, file);
    }
}

void Render_DrawModelImmediate(sptr arg0, s32 renderMode, s32 **model, sptr matrix, s32 projected,
                   sptr lights, s32 *segment, s32 group, s32 arg8) {
    s32 *obj;
    s32 *list;
    s32 *entry;
    s32 count, i;
    (void) segment;
    if (Render_SetupMaterial((void *)arg0, arg8) == 0) return;
    if (!projected) T2R_LoadMatrix((void *)matrix);
    if (lights) T2R_Lights1((void *)lights);
    if (renderMode != -1) Render_SetRenderMode(renderMode);
    CCache__LockForDisplayList(0, model);
    obj = *model;
    list = CISet__GetBlock(CISet__GetBlock(obj, 2), group);
    count = *list;
    for (i = 0; i < count; i++) {
        entry = CISet__GetBlock(list, i);
        T2R_StagePart(CISet__GetBlock(entry, 1), (void *)matrix, projected ? 1 : 0, NULL,
                      segment ? (void *)segment : CISet__GetBlock(obj, 0), 0, 0, arg8);
    }
}

sptr Texture_RequestSync(void *);                          /* extern */

void Model_RequestTextures(sptr *arg0)
{
  s32 *temp_v0;
  s32 *temp_v0_2;
  s32 temp_s2;
  s32 temp_s4;
  sptr temp_v0_4;
  s32 var_s0;
  s32 var_s1;
  void *temp_v0_3;
  temp_v0 = CISet__GetBlock(*arg0, 2);
  temp_s4 = *temp_v0;
  var_s1 = 0;
  if (temp_s4 > 0)
  {
    do
    {
      temp_v0_2 = CISet__GetBlock(temp_v0, var_s1);
      temp_s2 = *temp_v0_2;
      var_s0 = 0;
      if (temp_s2 > 0)
      {
        do
        {
          temp_v0_3 = CISet__GetBlock(CISet__GetBlock(temp_v0_2, var_s0), 0);
          if ((*((s32 *) (((s8 *) temp_v0_3) + 8))) != 0)
          {
            temp_v0_4 = Texture_RequestSync(temp_v0_3 + 8);
            if (temp_v0_4 != 0)
            {
              CCache__Unlock(0, temp_v0_4);
 do { } while (0);
            }
          }
          var_s0 += 1;
        }
        while (var_s0 < temp_s2);
      }
      var_s1 += 1;
    }
    while (var_s1 < temp_s4);
  }
}

void Model_TouchTextures(sptr *arg0) {
    s32 *temp_v0;
    s32 *temp_v0_2;
    s32 temp_a1;
    s32 temp_s2;
    s32 temp_s4;
    s32 var_s0;
    s32 var_s1;

    temp_v0 = CISet__GetBlock(*arg0, 2);
    temp_s4 = *temp_v0;
    var_s1 = 0;
    if (temp_s4 > 0) {
        do {
            temp_v0_2 = CISet__GetBlock(temp_v0, var_s1);
            temp_s2 = *temp_v0_2;
            var_s0 = 0;
            if (temp_s2 > 0) {
                do {
                    temp_a1 = ((s32 *) CISet__GetBlock(CISet__GetBlock(temp_v0_2, var_s0), 0))[2];
                    if (temp_a1 != 0) {
                        CCache__Touch(0, temp_a1);
                    }
                    var_s0 += 1;
                } while (var_s0 < temp_s2);
            }
            var_s1 += 1;
        } while (var_s1 < temp_s4);
    }
}

typedef struct {
    /* 0x00 */ s32 id;
    /* 0x04 */ s32 count;
} Handle;

void func_0020BFB0(Handle *arg0) {
    arg0->id = -1;
    arg0->count = 0;
}

void Render_ClearSortTrees(void) {
    sOpaqueSortFirst = NULL;
    sOpaqueSortRoot = NULL;
    sTranslucentSortFirst = NULL;
    sTranslucentSortRoot = NULL;
}
void *Render_SortTreeFind(Node8026E4F8 **arg0, u32 arg1);

void *Render_SortTreeFind(Node8026E4F8 **arg0, u32 arg1)
{
  u32 temp_v1;
  Node8026E4F8 *var_a0;
  Node8026E4F8 *var_v0;
  var_v0 = *arg0;
  var_a0 = 0;
  if (var_v0 != 0)
  {
    loop_1:
    temp_v1 = var_v0->key;
    if (var_v0->key)
    {
      var_a0 = var_v0;
    }
    else
    {
      var_a0 = var_v0;
    }
    if (temp_v1 != arg1)
    {
      if (arg1 < temp_v1)
      {
        var_v0 = var_a0->left;
      }
      else
      {
        var_v0 = var_a0->right;
      }
      if (var_v0 == 0)
      {
        goto block_6;
      }
      goto loop_1;
    }
  }
  else
  {
    block_6:
    var_v0 = var_a0;
  }
  return var_v0;
}

void Render_SortTreeInsert(TreeNode **root, TreeNode **empty_root, TreeNode *node, TreeNode *current) {
    if (current != 0) {
        if (node->key < current->key) {
            current->link18 = node;
            node->link1c = 0;
            node->link18 = 0;
            node->link14 = current;
            node->link10 = current->link10;
            if (current->link10 != 0)
                current->link10->link14 = node;
            current->link10 = node;
            if (*root == current)
                *root = node;
        } else {
            current->link1c = node;
            node->link1c = 0;
            node->link18 = 0;
            node->link14 = current->link14;
            if (current->link14 != 0)
                current->link14->link10 = node;
            node->link10 = current;
            current->link14 = node;
        }
    } else {
        *empty_root = node;
        *root = node;
        node->link1c = 0;
        node->link18 = 0;
        node->link14 = 0;
        node->link10 = 0;
    }
}
