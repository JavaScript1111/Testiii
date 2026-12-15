/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_MODELS_H
#define MINI_MODELS_H

#include "mesh.h"

enum model { ISLAND, KNOT, ROBOT, MODEL_COUNT };
const struct mesh *model_frame(enum model model, float yaw, float pitch, float zoom);

#endif
