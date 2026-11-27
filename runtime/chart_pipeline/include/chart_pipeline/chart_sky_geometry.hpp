#pragma once

#include <cstdint>

namespace ark::runtime {

class ChartCompilationService;

void* build_with_authored_arctap_spans(ChartCompilationService& service, void* logic, void* ast, uint32_t mode,
                                      void* (*factory)(void*, void*, uint32_t));

void* build_with_sky_ranges(ChartCompilationService& service, void* logic, void* ast, uint32_t mode,
                            void* (*factory)(void*, void*, uint32_t));

} // namespace ark::runtime
