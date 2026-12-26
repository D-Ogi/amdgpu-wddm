/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The driver's own DP capability rules (bc250_dp_train.c) for connector_link_test.c: the rate ladder, the clock limits
 * and the extended caps. The test has a model of the training itself, so the two training entries get other names. */
#define Bc250DpTrain Bc250DpTrainOfDriver
#define Bc250DpTrainBpc Bc250DpTrainBpcOfDriver
#include "../../shim/bc250_dp_train.c"
