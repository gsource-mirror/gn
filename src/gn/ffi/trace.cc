// Copyright 2026 The Chromium Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gn/ffi/trace.h"

#include <string_view>
#include <thread>

#include "util/ticks.h"

std::unique_ptr<TraceItem> NewTraceItem(uint8_t type, rust::Str name) {
  auto item = std::make_unique<TraceItem>(
      static_cast<TraceItem::Type>(type),
      std::string_view(name.data(), name.size()), std::this_thread::get_id());
  item->set_begin(TicksNow());
  return item;
}

void FinishTraceItem(std::unique_ptr<TraceItem> item) {
  item->set_end(TicksNow());
  AddTrace(std::move(item));
}
