// SPDX-License-Identifier: MIT
#include "pipeline/post_process.hpp"

#include <boost/asio/any_io_executor.hpp>

namespace eros::server::pipeline {

// The grading, memory and insight writes of a finished turn have no body here yet. The task that
// makes them owns the inputs.
// NOLINTBEGIN(performance-unnecessary-value-param)
void spawn_post_process(const boost::asio::any_io_executor& /*executor*/,
                        PostProcessInputs /*inputs*/) {}
// NOLINTEND(performance-unnecessary-value-param)

} // namespace eros::server::pipeline
