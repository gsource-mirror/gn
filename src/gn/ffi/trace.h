// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef TOOLS_GN_FFI_TRACE_H_
#define TOOLS_GN_FFI_TRACE_H_

#include <cstdint>
#include <memory>

#include "cxx.h"
#include "gn/trace.h"

std::unique_ptr<TraceItem> NewTraceItem(uint8_t type, rust::Str name);
void FinishTraceItem(std::unique_ptr<TraceItem> item);

#endif  // TOOLS_GN_FFI_TRACE_H_
