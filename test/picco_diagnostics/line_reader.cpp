#include <cassert>
#include <cstring>

#include "../../src/util/DiagnosticLineReader.h"
#include "../../src/util/DiagnosticRenderTracker.h"
#include "../../src/util/DiagnosticReplyBuffer.h"

int main() {
  DiagnosticLineReader reader;
  for (const char c : "D ON") {
    if (c) assert(reader.push(c) == nullptr);
  }
  assert(std::strcmp(reader.push('\n'), "D ON") == 0);
  assert(reader.push('a') == nullptr);
  assert(reader.push('\r') == nullptr);
  assert(std::strcmp(reader.push('\n'), "a") == 0);
  for (size_t i = 0; i < DiagnosticLineReader::CAPACITY; ++i) assert(reader.push('x') == nullptr);
  assert(reader.push('\n') == nullptr);
  assert(reader.push('b') == nullptr);
  assert(std::strcmp(reader.push('\n'), "b") == 0);
  assert(reader.push('D') == nullptr);
  assert(reader.push('\0') == nullptr);
  assert(reader.push('\n') == nullptr);

  DiagnosticReplyBuffer reply;
  assert(reply.format("@diag data %d %s\n", 42, "abcd"));
  assert(!reply.format("overwritten"));
  assert(reply.remaining() == strlen("@diag data 42 abcd\n"));
  reply.advance(0);  // A backpressured writer may make no progress.
  assert(reply.pending());
  reply.advance(6);
  assert(std::strcmp(reply.data(), "data 42 abcd\n") == 0);
  reply.advance(reply.remaining());
  assert(!reply.pending());
  assert(!reply.format("%0*d", static_cast<int>(DiagnosticReplyBuffer::CAPACITY), 0));
  assert(!reply.pending());

  DiagnosticRenderTracker renders;
  assert(!renders.busy() && renders.completedRenders() == 0);
  renders.posted();
  assert(renders.busy());  // Notification is queued, before the renderer acquires its lock.
  renders.posted();
  renders.completed(1);
  assert(renders.busy() && renders.completedRenders() == 1);  // A later notification survives the first paint.
  renders.completed(1);
  assert(!renders.busy() && renders.completedRenders() == 2);
}
