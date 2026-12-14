/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MINI_MODELS_H
#define MINI_MODELS_H

#include "mesh.h"

enum model { ISLAND, KNOT, ROBOT, MODEL_COUNT };
void make_model(enum model model);
const struct mesh *project_model(float yaw, float pitch, float zoom);

#endif
