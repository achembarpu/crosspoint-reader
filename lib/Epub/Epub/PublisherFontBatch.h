#pragma once

#include <ZipFile.h>

#include "PublisherFontBytes.h"
#include "PublisherFontManifest.h"
#include "PublisherFontSources.h"
#include "css/PublisherFontSelection.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

// A source-only batch; no renderer registrations or section writes occur here.
// A successful owner must pin these buffers while any FreeType face or cached
// page can reference them. Protected books must not enter this path.
namespace publisherFontBatch {
enum class Inspection : uint8_t { Supported, Unsupported, Unavailable };
enum class Status : uint8_t { Ready, NoFaces, Invalid, Unavailable };
struct SourceView {
  const uint8_t* bytes = nullptr;
  size_t size = 0;
};
struct Operations {
  void* context = nullptr;
  Inspection (*inspect)(void*, const uint8_t*, size_t) = nullptr;
  bool (*sha256)(void*, const uint8_t*, size_t, publisherFontManifest::Digest&) = nullptr;
};

class Batch {
 public:
  Batch(const Batch&) = delete;
  Batch& operator=(const Batch&) = delete;
  // The caller must pass the face table hydrated from this exact validated CSS
  // generation. The generation protects later lookups; it cannot prove that
  // an independently supplied table belongs to that generation.
  static Status prepare(ZipFile& zip, const PublisherFontTable& table, const publisherFontManifest::Plan& plan,
                        const publisherFontManifest::Generation& generation, size_t otherResidentBytes,
                        const Operations& ops, std::unique_ptr<Batch>& output,
                        void (*yield)(void*) = nullptr, void* yieldContext = nullptr) {
    if (output || otherResidentBytes > publisherFontBytes::MAX_RESIDENT_BYTES || !plan.validFor(table.familyCount()))
      return Status::Invalid;
    if (!plan.families) return Status::NoFaces;
    if (!ops.inspect || !ops.sha256) return Status::Invalid;
    bool hasGeneration = false;
    for (const auto byte : generation) hasGeneration = hasGeneration || byte != 0;
    if (!hasGeneration) return Status::Invalid;
    auto next = std::unique_ptr<Batch>(new (std::nothrow) Batch);
    if (!next) return Status::Unavailable;
    next->generation_ = generation;
    if (next->paths_.build(table) != PublisherFontSources::Result::Ok) return Status::Unavailable;
    Context context{*next, table, plan, otherResidentBytes, ops, yield, yieldContext};
    if (next->paths_.count()) {
      const auto result = zip.withProbedMembers(next->paths_.paths(), next->paths_.count(), visit, &context, yield, yieldContext);
      if (result != ZipFile::ProbeStatus::Complete) return Status::Unavailable;
    } else if (!visitFamilies(context, nullptr)) {
      return Status::Unavailable;
    }
    output = std::move(next);
    return Status::Ready;
  }
  size_t residentBytes() const { return residentBytes_; }
  const publisherFontManifest::Collector& manifest() const { return manifest_; }
  publisherFontManifest::ResolveResult resolve(const publisherFontManifest::Generation& generation,
                                               uint8_t family, uint8_t style, uint8_t& face,
                                               publisherFontManifest::Digest& digest) const {
    using publisherFontManifest::ResolveResult;
    if (generation != generation_) return ResolveResult::Unavailable;
    size_t left = 0, right = manifest_.size();
    const publisherFontManifest::Entry key{family, style, publisherFontManifest::NO_FACE, {}};
    while (left < right) {
      const size_t middle = left + (right - left) / 2;
      if (publisherFontManifest::precedes(manifest_[middle], key)) left = middle + 1;
      else right = middle;
    }
    if (left == manifest_.size() || manifest_[left].family != family || manifest_[left].style != style)
      return ResolveResult::Unavailable;
    const auto& outcome = manifest_[left];
    if (outcome.face != publisherFontManifest::NO_FACE && !sourceBytes(outcome.face).bytes)
      return ResolveResult::Unavailable;
    face = outcome.face;
    digest = outcome.digest;
    return ResolveResult::Available;
  }
  // Views are immutable, valid only while pinned, and available only for an
  // exact planned family/style outcome. A shared source is not authorization.
  SourceView selectedBytes(const publisherFontManifest::Generation& generation, uint8_t family, uint8_t style) const {
    uint8_t face = publisherFontManifest::NO_FACE;
    publisherFontManifest::Digest digest{};
    if (resolve(generation, family, style, face, digest) != publisherFontManifest::ResolveResult::Available ||
        face == publisherFontManifest::NO_FACE) return {};
    return sourceBytes(face);
  }

 private:
  SourceView sourceBytes(size_t face) const {
    const uint8_t source = paths_.sourceForFace(face);
    if (source == PublisherFontSources::INVALID_SOURCE || sources_[source].state != State::Ready) return {};
    return {sources_[source].buffer.bytes.get(), sources_[source].buffer.size};
  }
  Batch() = default;
  enum class State : uint8_t { Unseen, Ready, Unsupported };
  struct Source {
    publisherFontBytes::Buffer buffer;
    publisherFontManifest::Digest digest{};
    State state = State::Unseen;
  };
  struct Context {
    Batch& batch;
    const PublisherFontTable& table;
    const publisherFontManifest::Plan& plan;
    size_t otherResidentBytes;
    const Operations& ops;
    void (*yield)(void*);
    void* yieldContext;
  };
  static bool visit(void* raw, ZipFile::MemberSession& session) {
    return visitFamilies(*static_cast<Context*>(raw), &session);
  }
  static bool visitFamilies(Context& context, ZipFile::MemberSession* session) {
    using publisherFontSelection::Attempt;
    for (uint8_t family = 1; family <= context.table.familyCount(); ++family) {
      if (!(context.plan.families & (uint64_t(1) << (family - 1)))) continue;
      if (!context.table.selectFamily(family)) return false;
      for (uint8_t style = 0; style < 4; ++style) {
        if (!(context.plan.styles[family - 1] & (uint8_t(1) << style))) continue;
        if (context.yield) context.yield(context.yieldContext);
        const auto selected = publisherFontSelection::selectFace(context.table, family, style, [&](uint8_t face) {
          const uint8_t source = context.batch.paths_.sourceForFace(face);
          if (source == PublisherFontSources::INVALID_SOURCE) return Attempt::Unsupported;
          auto& cached = context.batch.sources_[source];
          if (cached.state == State::Ready) return Attempt::Ready;
          if (cached.state == State::Unsupported) return Attempt::Unsupported;
          if (!session) return Attempt::Unavailable;
          const auto* entry = session->result(source);
          if (!entry || entry->state == ZipFile::MemberState::Ambiguous) return Attempt::Unavailable;
          if (entry->state == ZipFile::MemberState::Missing) return Attempt::Missing;
          if (entry->uncompressedSize > publisherFontBytes::MAX_FACE_BYTES) return Attempt::Unavailable;
          publisherFontBytes::Buffer bytes;
          const auto read = publisherFontBytes::read(static_cast<size_t>(entry->uncompressedSize), true,
              context.otherResidentBytes + context.batch.residentBytes_,
              [&](Print& sink) { return session->read(source, sink); }, bytes);
          if (read != publisherFontBytes::Result::Ready) return Attempt::Unavailable;
          switch (context.ops.inspect(context.ops.context, bytes.bytes.get(), bytes.size)) {
            case Inspection::Unsupported:
              cached.state = State::Unsupported;
              return Attempt::Unsupported;
            case Inspection::Unavailable:
              return Attempt::Unavailable;
            case Inspection::Supported:
              break;
            default:
              return Attempt::Unavailable;
          }
          if (!context.ops.sha256(context.ops.context, bytes.bytes.get(), bytes.size, cached.digest))
            return Attempt::Unavailable;
          context.batch.residentBytes_ += bytes.capacity;
          cached.buffer = std::move(bytes);
          cached.state = State::Ready;
          return Attempt::Ready;
        });
        if (selected.status == publisherFontSelection::Status::Unavailable ||
            selected.status == publisherFontSelection::Status::Invalid) return false;
        publisherFontManifest::Entry outcome{family, style, publisherFontManifest::NO_FACE, {}};
        if (selected.status == publisherFontSelection::Status::Selected) {
          const auto source = context.batch.paths_.sourceForFace(selected.face);
          if (source == PublisherFontSources::INVALID_SOURCE || context.batch.sources_[source].state != State::Ready)
            return false;
          outcome.face = selected.face;
          outcome.digest = context.batch.sources_[source].digest;
        }
        if (!context.batch.manifest_.record(outcome)) return false;
      }
    }
    return true;
  }

  publisherFontManifest::Generation generation_{};
  PublisherFontSources paths_;
  std::array<Source, PublisherFontTable::MAX_FACES> sources_{};
  publisherFontManifest::Collector manifest_;
  size_t residentBytes_ = 0;
};
}  // namespace publisherFontBatch
