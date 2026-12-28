/* made by draw3d's demo/gcn/sh/mk */
static u32int shvs[] = {
	0xe0382000, 0x80000400, /* buffer_load_dwordx4 v[4:7], v0, s[0:3], 0 idxen */
	0xe0382010, 0x80000800, /* buffer_load_dwordx4 v[8:11], v0, s[0:3], 0 idxen offset:16 */
	0xe0382020, 0x80000c00, /* buffer_load_dwordx4 v[12:15], v0, s[0:3], 0 idxen offset:32 */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0xf80008cf, 0x07060504, /* exp pos0 v4, v5, v6, v7 done */
	0xf800020f, 0x0b0a0908, /* exp param0 v8, v9, v10, v11 */
	0xf800021f, 0x0f0e0d0c, /* exp param1 v12, v13, v14, v15 */
	0xbf8c0f0f, /* s_waitcnt expcnt(0) */
	0xbf810000, /* s_endpgm */
};
static u32int shpsflat[] = {
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpstex[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0xf0800f00, 0x00820808, /* image_sample v[8:11], v[8:9], s[8:15], s[16:19] dmask:0xf */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x10081104, /* v_mul_f32_e32 v4, v4, v8 */
	0x100a1305, /* v_mul_f32_e32 v5, v5, v9 */
	0x100c1506, /* v_mul_f32_e32 v6, v6, v10 */
	0x100e1707, /* v_mul_f32_e32 v7, v7, v11 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpsmul[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xc0cc010c, /* s_load_dwordx8 s[24:31], s[0:1], 0xc */
	0xc08a0114, /* s_load_dwordx4 s[20:23], s[0:1], 0x14 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xc8300600, /* v_interp_p1_f32 v12, v0, attr1.z */
	0xc8340700, /* v_interp_p1_f32 v13, v0, attr1.w */
	0xc8310601, /* v_interp_p2_f32 v12, v1, attr1.z */
	0xc8350701, /* v_interp_p2_f32 v13, v1, attr1.w */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0xf0800f00, 0x00820808, /* image_sample v[8:11], v[8:9], s[8:15], s[16:19] dmask:0xf */
	0xf0800f00, 0x00a60c0c, /* image_sample v[12:15], v[12:13], s[24:31], s[20:23] dmask:0xf */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x10081104, /* v_mul_f32_e32 v4, v4, v8 */
	0x100a1305, /* v_mul_f32_e32 v5, v5, v9 */
	0x100c1506, /* v_mul_f32_e32 v6, v6, v10 */
	0x100e1707, /* v_mul_f32_e32 v7, v7, v11 */
	0x10081904, /* v_mul_f32_e32 v4, v4, v12 */
	0x100a1b05, /* v_mul_f32_e32 v5, v5, v13 */
	0x100c1d06, /* v_mul_f32_e32 v6, v6, v14 */
	0x100e1f07, /* v_mul_f32_e32 v7, v7, v15 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpsyuv[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xc0cc010c, /* s_load_dwordx8 s[24:31], s[0:1], 0xc */
	0xc08a0114, /* s_load_dwordx4 s[20:23], s[0:1], 0x14 */
	0xc0d00118, /* s_load_dwordx8 s[32:39], s[0:1], 0x18 */
	0xc0940120, /* s_load_dwordx4 s[40:43], s[0:1], 0x20 */
	0xc0d60124, /* s_load_dwordx8 s[44:51], s[0:1], 0x24 */
	0xc09a012c, /* s_load_dwordx4 s[52:55], s[0:1], 0x2c */
	0xc05c0130, /* s_load_dwordx2 s[56:57], s[0:1], 0x30 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0x10141038, /* v_mul_f32_e32 v10, s56, v8 */
	0x10161239, /* v_mul_f32_e32 v11, s57, v9 */
	0xf0800100, 0x00820808, /* image_sample v8, v[8:9], s[8:15], s[16:19] dmask:0x1 */
	0xf0800100, 0x00a6090a, /* image_sample v9, v[10:11], s[24:31], s[20:23] dmask:0x1 */
	0xf0800100, 0x01480a0a, /* image_sample v10, v[10:11], s[32:39], s[40:43] dmask:0x1 */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x7e1e022f, /* v_mov_b32_e32 v15, s47 */
	0x3e1e102c, /* v_mac_f32_e32 v15, s44, v8 */
	0x3e1e122d, /* v_mac_f32_e32 v15, s45, v9 */
	0x7e1c022e, /* v_mov_b32_e32 v14, s46 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x10081f04, /* v_mul_f32_e32 v4, v4, v15 */
	0x7e1e0233, /* v_mov_b32_e32 v15, s51 */
	0x3e1e1030, /* v_mac_f32_e32 v15, s48, v8 */
	0x3e1e1231, /* v_mac_f32_e32 v15, s49, v9 */
	0x7e1c0232, /* v_mov_b32_e32 v14, s50 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x100a1f05, /* v_mul_f32_e32 v5, v5, v15 */
	0x7e1e0237, /* v_mov_b32_e32 v15, s55 */
	0x3e1e1034, /* v_mac_f32_e32 v15, s52, v8 */
	0x3e1e1235, /* v_mac_f32_e32 v15, s53, v9 */
	0x7e1c0236, /* v_mov_b32_e32 v14, s54 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x100c1f06, /* v_mul_f32_e32 v6, v6, v15 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpsflatk[] = {
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0x7e1202ff, 0x3b008081, /* v_mov_b32_e32 v9, 0x3b008081 */
	0xd2a80008, 0x041a0b04, /* v_max3_f32 v8, v4, v5, v6 */
	0x20100f08, /* v_max_f32_e32 v8, v8, v7 */
	0x7c281308, /* v_cmpx_gt_f32_e32 vcc, v8, v9 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpstexk[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0xf0800f00, 0x00820808, /* image_sample v[8:11], v[8:9], s[8:15], s[16:19] dmask:0xf */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x10081104, /* v_mul_f32_e32 v4, v4, v8 */
	0x100a1305, /* v_mul_f32_e32 v5, v5, v9 */
	0x100c1506, /* v_mul_f32_e32 v6, v6, v10 */
	0x100e1707, /* v_mul_f32_e32 v7, v7, v11 */
	0x7e1202ff, 0x3b008081, /* v_mov_b32_e32 v9, 0x3b008081 */
	0xd2a80008, 0x041a0b04, /* v_max3_f32 v8, v4, v5, v6 */
	0x20100f08, /* v_max_f32_e32 v8, v8, v7 */
	0x7c281308, /* v_cmpx_gt_f32_e32 vcc, v8, v9 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpsmulk[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xc0cc010c, /* s_load_dwordx8 s[24:31], s[0:1], 0xc */
	0xc08a0114, /* s_load_dwordx4 s[20:23], s[0:1], 0x14 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xc8300600, /* v_interp_p1_f32 v12, v0, attr1.z */
	0xc8340700, /* v_interp_p1_f32 v13, v0, attr1.w */
	0xc8310601, /* v_interp_p2_f32 v12, v1, attr1.z */
	0xc8350701, /* v_interp_p2_f32 v13, v1, attr1.w */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0xf0800f00, 0x00820808, /* image_sample v[8:11], v[8:9], s[8:15], s[16:19] dmask:0xf */
	0xf0800f00, 0x00a60c0c, /* image_sample v[12:15], v[12:13], s[24:31], s[20:23] dmask:0xf */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x10081104, /* v_mul_f32_e32 v4, v4, v8 */
	0x100a1305, /* v_mul_f32_e32 v5, v5, v9 */
	0x100c1506, /* v_mul_f32_e32 v6, v6, v10 */
	0x100e1707, /* v_mul_f32_e32 v7, v7, v11 */
	0x10081904, /* v_mul_f32_e32 v4, v4, v12 */
	0x100a1b05, /* v_mul_f32_e32 v5, v5, v13 */
	0x100c1d06, /* v_mul_f32_e32 v6, v6, v14 */
	0x100e1f07, /* v_mul_f32_e32 v7, v7, v15 */
	0x7e1202ff, 0x3b008081, /* v_mov_b32_e32 v9, 0x3b008081 */
	0xd2a80008, 0x041a0b04, /* v_max3_f32 v8, v4, v5, v6 */
	0x20100f08, /* v_max_f32_e32 v8, v8, v7 */
	0x7c281308, /* v_cmpx_gt_f32_e32 vcc, v8, v9 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
static u32int shpsyuvk[] = {
	0xc0c40100, /* s_load_dwordx8 s[8:15], s[0:1], 0x0 */
	0xc0880108, /* s_load_dwordx4 s[16:19], s[0:1], 0x8 */
	0xc0cc010c, /* s_load_dwordx8 s[24:31], s[0:1], 0xc */
	0xc08a0114, /* s_load_dwordx4 s[20:23], s[0:1], 0x14 */
	0xc0d00118, /* s_load_dwordx8 s[32:39], s[0:1], 0x18 */
	0xc0940120, /* s_load_dwordx4 s[40:43], s[0:1], 0x20 */
	0xc0d60124, /* s_load_dwordx8 s[44:51], s[0:1], 0x24 */
	0xc09a012c, /* s_load_dwordx4 s[52:55], s[0:1], 0x2c */
	0xc05c0130, /* s_load_dwordx2 s[56:57], s[0:1], 0x30 */
	0xbe84047e, /* s_mov_b64 s[4:5], exec */
	0xbefe0a7e, /* s_wqm_b64 exec, exec */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8200400, /* v_interp_p1_f32 v8, v0, attr1.x */
	0xc8240500, /* v_interp_p1_f32 v9, v0, attr1.y */
	0xc8210401, /* v_interp_p2_f32 v8, v1, attr1.x */
	0xc8250501, /* v_interp_p2_f32 v9, v1, attr1.y */
	0xbf8c007f, /* s_waitcnt lgkmcnt(0) */
	0x10141038, /* v_mul_f32_e32 v10, s56, v8 */
	0x10161239, /* v_mul_f32_e32 v11, s57, v9 */
	0xf0800100, 0x00820808, /* image_sample v8, v[8:9], s[8:15], s[16:19] dmask:0x1 */
	0xf0800100, 0x00a6090a, /* image_sample v9, v[10:11], s[24:31], s[20:23] dmask:0x1 */
	0xf0800100, 0x01480a0a, /* image_sample v10, v[10:11], s[32:39], s[40:43] dmask:0x1 */
	0xbefe0404, /* s_mov_b64 exec, s[4:5] */
	0xbefc0302, /* s_mov_b32 m0, s2 */
	0xc8100002, /* v_interp_p1_f32 v4, v2, attr0.x */
	0xc8140102, /* v_interp_p1_f32 v5, v2, attr0.y */
	0xc8180202, /* v_interp_p1_f32 v6, v2, attr0.z */
	0xc81c0302, /* v_interp_p1_f32 v7, v2, attr0.w */
	0xc8110003, /* v_interp_p2_f32 v4, v3, attr0.x */
	0xc8150103, /* v_interp_p2_f32 v5, v3, attr0.y */
	0xc8190203, /* v_interp_p2_f32 v6, v3, attr0.z */
	0xc81d0303, /* v_interp_p2_f32 v7, v3, attr0.w */
	0xbf8c0f70, /* s_waitcnt vmcnt(0) */
	0x7e1e022f, /* v_mov_b32_e32 v15, s47 */
	0x3e1e102c, /* v_mac_f32_e32 v15, s44, v8 */
	0x3e1e122d, /* v_mac_f32_e32 v15, s45, v9 */
	0x7e1c022e, /* v_mov_b32_e32 v14, s46 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x10081f04, /* v_mul_f32_e32 v4, v4, v15 */
	0x7e1e0233, /* v_mov_b32_e32 v15, s51 */
	0x3e1e1030, /* v_mac_f32_e32 v15, s48, v8 */
	0x3e1e1231, /* v_mac_f32_e32 v15, s49, v9 */
	0x7e1c0232, /* v_mov_b32_e32 v14, s50 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x100a1f05, /* v_mul_f32_e32 v5, v5, v15 */
	0x7e1e0237, /* v_mov_b32_e32 v15, s55 */
	0x3e1e1034, /* v_mac_f32_e32 v15, s52, v8 */
	0x3e1e1235, /* v_mac_f32_e32 v15, s53, v9 */
	0x7e1c0236, /* v_mov_b32_e32 v14, s54 */
	0xd282080f, 0x043e150e, /* v_mad_f32 v15, v14, v10, v15 clamp */
	0x100c1f06, /* v_mul_f32_e32 v6, v6, v15 */
	0x7e1202ff, 0x3b008081, /* v_mov_b32_e32 v9, 0x3b008081 */
	0xd2a80008, 0x041a0b04, /* v_max3_f32 v8, v4, v5, v6 */
	0x20100f08, /* v_max_f32_e32 v8, v8, v7 */
	0x7c281308, /* v_cmpx_gt_f32_e32 vcc, v8, v9 */
	0x5e080b04, /* v_cvt_pkrtz_f16_f32_e32 v4, v4, v5 */
	0x5e0a0f06, /* v_cvt_pkrtz_f16_f32_e32 v5, v6, v7 */
	0xf8001c0f, 0x00000504, /* exp mrt0 v4, v4, v5, v5 done compr vm */
	0xbf810000, /* s_endpgm */
};
