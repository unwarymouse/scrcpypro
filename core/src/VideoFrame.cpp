#include "sp/VideoFrame.h"

#include <type_traits>

// Frames are handed between the decode thread and the GUI by moving them through a
// single-slot mailbox, so moves must never throw.
static_assert(std::is_nothrow_move_constructible_v<sp::VideoFrame>);
static_assert(std::is_nothrow_move_assignable_v<sp::VideoFrame>);
