// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2025 lsfg-vk
// SPDX-License-Identifier: GPL-3.0-or-later

// Internal image and uniform layouts shared by the two graphs.
#pragma once
#include "lsfg.h"

#define LSFG_FORMAT VK_FORMAT_R8G8B8A8_UNORM
enum { PROBE_MIP = 2 };   // lsfg_chain_probe: the flow input at a quarter of its size (240x135 for 1080p at 50 %)
static VkExtent2D halve(VkExtent2D e) { return (VkExtent2D){(e.width + 1) >> 1, (e.height + 1) >> 1}; }

// A slot is one (generations, generation) pair: generation gen of count generated frames between two game frames
static size_t gen_slot(size_t count, size_t gen) { return (count - 1) * count / 2 + gen; }
static size_t slot_count(size_t slot) { size_t count = 1; while (gen_slot(count + 1, 0) <= slot) count++; return count; }
static size_t slot_gen(size_t slot) { return slot - gen_slot(slot_count(slot), 0); }
static float slot_timestamp(size_t slot) { return (float)(slot_gen(slot) + 1) / (float)(slot_count(slot) + 1); }

typedef struct { uint32_t input_offset[2], color, hdr; float inverse_scale, timestamp; uint32_t pad[2]; } l4_constants;
_Static_assert(sizeof(l4_constants) == 32, "LSFG 4 constant buffer");
