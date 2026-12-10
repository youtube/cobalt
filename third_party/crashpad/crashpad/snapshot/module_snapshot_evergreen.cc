// Copyright 2020 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "snapshot/module_snapshot_evergreen.h"

#include <elf.h>
#include <endian.h>
#include <string.h>

#include <algorithm>
#include <utility>

#include "base/files/file_path.h"
#include "base/logging.h"
#include "snapshot/crashpad_types/image_annotation_reader.h"
#include "snapshot/memory_snapshot_generic.h"
#include "util/misc/elf_note_types.h"

namespace crashpad {
namespace internal {

namespace {

// Safety bounds when reading untrusted memory from a crashed process.
constexpr size_t kMaxPhdrs = 128;
constexpr size_t kMaxNoteSegmentSize = 64 * 1024;

uint64_t AlignUp4(uint64_t value) {
  return (value + 3) & ~uint64_t{3};
}

template <typename PhdrType>
bool FindCrashpadInfoInPhdrs(ProcessMemoryRange* range,
                             uint64_t base_address,
                             uint64_t phdr_table,
                             size_t phdr_table_num,
                             std::unique_ptr<CrashpadInfoReader>* out_info) {
  const size_t num_phdrs = std::min(phdr_table_num, kMaxPhdrs);
  std::vector<PhdrType> phdrs(num_phdrs);
  if (!range->Read(phdr_table, num_phdrs * sizeof(PhdrType), phdrs.data())) {
    return false;
  }

  for (const PhdrType& phdr : phdrs) {
    if (phdr.p_type != PT_NOTE) {
      continue;
    }

    const uint64_t note_size = phdr.p_memsz ? phdr.p_memsz : phdr.p_filesz;
    if (note_size == 0 || note_size > kMaxNoteSegmentSize) {
      continue;
    }
    const uint64_t seg_addr = base_address + phdr.p_vaddr;
    if (seg_addr + note_size < seg_addr) {
      continue;
    }

    // Read the entire PT_NOTE segment in one bulk read.
    std::vector<uint8_t> note_buf(static_cast<size_t>(note_size));
    if (!range->Read(seg_addr, note_buf.size(), note_buf.data())) {
      continue;
    }

    size_t pos = 0;
    while (pos + sizeof(Elf32_Nhdr) <= note_buf.size()) {
      Elf32_Nhdr nhdr;
      memcpy(&nhdr, note_buf.data() + pos, sizeof(nhdr));
      const size_t name_pos = pos + sizeof(nhdr);
      const uint64_t name_aligned = AlignUp4(nhdr.n_namesz);
      const uint64_t desc_pos = name_pos + name_aligned;
      const uint64_t desc_aligned = AlignUp4(nhdr.n_descsz);
      const uint64_t next_pos = desc_pos + desc_aligned;
      if (desc_pos < name_pos || next_pos < desc_pos ||
          next_pos > note_buf.size()) {
        break;
      }

      constexpr size_t kExpectedNameSize = sizeof(CRASHPAD_ELF_NOTE_NAME);
      if (nhdr.n_type == CRASHPAD_ELF_NOTE_TYPE_CRASHPAD_INFO &&
          nhdr.n_namesz == kExpectedNameSize &&
          memcmp(note_buf.data() + name_pos, CRASHPAD_ELF_NOTE_NAME,
                 kExpectedNameSize) == 0) {
        VMOffset offset = 0;
        if (range->Is64Bit() && nhdr.n_descsz >= sizeof(int64_t)) {
          int64_t offset64 = 0;
          memcpy(&offset64, note_buf.data() + desc_pos, sizeof(offset64));
          offset = offset64;
        } else if (!range->Is64Bit() && nhdr.n_descsz >= sizeof(int32_t)) {
          int32_t offset32 = 0;
          memcpy(&offset32, note_buf.data() + desc_pos, sizeof(offset32));
          offset = offset32;
        } else {
          pos = static_cast<size_t>(next_pos);
          continue;
        }

        const VMAddress desc_addr = seg_addr + desc_pos;
        const VMAddress info_address = desc_addr + offset;
        auto info = std::make_unique<CrashpadInfoReader>();
        if (info->Initialize(range, info_address)) {
          *out_info = std::move(info);
          return true;
        }
      }

      pos = static_cast<size_t>(next_pos);
    }
  }
  return false;
}

}  // namespace

ModuleSnapshotEvergreen::ModuleSnapshotEvergreen(
    const std::string& name,
    ModuleSnapshot::ModuleType type,
    uint64_t address,
    uint64_t size,
    std::vector<uint8_t> build_id,
    uint64_t phdr_table,
    size_t phdr_table_num,
    ProcessMemoryRange* process_memory_range,
    const ProcessMemory* process_memory)
    : ModuleSnapshot(),
      name_(name),
      address_(address),
      size_(size),
      build_id_(std::move(build_id)),
      phdr_table_(phdr_table),
      phdr_table_num_(phdr_table_num),
      process_memory_range_(process_memory_range),
      process_memory_(process_memory),
      type_(type),
      initialized_(),
      crashpad_info_(),
      streams_() {
  INITIALIZATION_STATE_SET_INITIALIZING(initialized_);
  if (phdr_table_ != 0 && phdr_table_num_ > 0 && process_memory_range_) {
    if (process_memory_range_->Is64Bit()) {
      FindCrashpadInfoInPhdrs<Elf64_Phdr>(process_memory_range_,
                                          address_,
                                          phdr_table_,
                                          phdr_table_num_,
                                          &crashpad_info_);
    } else {
      FindCrashpadInfoInPhdrs<Elf32_Phdr>(process_memory_range_,
                                          address_,
                                          phdr_table_,
                                          phdr_table_num_,
                                          &crashpad_info_);
    }
  }
  INITIALIZATION_STATE_SET_VALID(initialized_);
}

ModuleSnapshotEvergreen::~ModuleSnapshotEvergreen() = default;

bool ModuleSnapshotEvergreen::Initialize() {
  return true;
}

bool ModuleSnapshotEvergreen::GetCrashpadOptions(
    CrashpadInfoClientOptions* options) {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);

  if (!crashpad_info_) {
    return false;
  }

  options->crashpad_handler_behavior =
      crashpad_info_->CrashpadHandlerBehavior();
  options->system_crash_reporter_forwarding =
      crashpad_info_->SystemCrashReporterForwarding();
  options->gather_indirectly_referenced_memory =
      crashpad_info_->GatherIndirectlyReferencedMemory();
  options->indirectly_referenced_memory_cap =
      crashpad_info_->IndirectlyReferencedMemoryCap();
  return true;
}

std::string ModuleSnapshotEvergreen::Name() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return name_;
}

uint64_t ModuleSnapshotEvergreen::Address() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return address_;
}

uint64_t ModuleSnapshotEvergreen::Size() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return size_;
}

time_t ModuleSnapshotEvergreen::Timestamp() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return 0;
}

void ModuleSnapshotEvergreen::FileVersion(uint16_t* version_0,
                                          uint16_t* version_1,
                                          uint16_t* version_2,
                                          uint16_t* version_3) const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  *version_0 = 0;
  *version_1 = 0;
  *version_2 = 0;
  *version_3 = 0;
}

void ModuleSnapshotEvergreen::SourceVersion(uint16_t* version_0,
                                            uint16_t* version_1,
                                            uint16_t* version_2,
                                            uint16_t* version_3) const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  *version_0 = 0;
  *version_1 = 0;
  *version_2 = 0;
  *version_3 = 0;
}

ModuleSnapshot::ModuleType ModuleSnapshotEvergreen::GetModuleType() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return type_;
}

void ModuleSnapshotEvergreen::UUIDAndAge(crashpad::UUID* uuid,
                                         uint32_t* age) const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  *age = 0;

  // TODO: Add build id
  // auto build_id = BuildID();
  // build_id.insert(
  //     build_id.end(), 16 - std::min(build_id.size(), size_t{16}), '\0');
  // uuid->InitializeFromBytes(build_id.data());

  // TODO(scottmg): https://crashpad.chromium.org/bug/229. These are
  // endian-swapped to match FileID::ConvertIdentifierToUUIDString() in
  // Breakpad. This is necessary as this identifier is used for symbol lookup.
  // uuid->data_1 = htobe32(uuid->data_1);
  // uuid->data_2 = htobe16(uuid->data_2);
  // uuid->data_3 = htobe16(uuid->data_3);
}

std::string ModuleSnapshotEvergreen::DebugFileName() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return base::FilePath(Name()).BaseName().value();
}

std::vector<uint8_t> ModuleSnapshotEvergreen::BuildID() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return build_id_;
}

std::vector<std::string> ModuleSnapshotEvergreen::AnnotationsVector() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return std::vector<std::string>();
}

std::map<std::string, std::string>
ModuleSnapshotEvergreen::AnnotationsSimpleMap() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  std::map<std::string, std::string> annotations;
  if (crashpad_info_ && crashpad_info_->SimpleAnnotations() &&
      process_memory_range_) {
    ImageAnnotationReader reader(process_memory_range_);
    reader.SimpleMap(crashpad_info_->SimpleAnnotations(), &annotations);
  }
  return annotations;
}

std::vector<AnnotationSnapshot> ModuleSnapshotEvergreen::AnnotationObjects()
    const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  std::vector<AnnotationSnapshot> annotations;
  if (crashpad_info_ && crashpad_info_->AnnotationsList() &&
      process_memory_range_) {
    ImageAnnotationReader reader(process_memory_range_);
    reader.AnnotationsList(crashpad_info_->AnnotationsList(), &annotations);
  }
  return annotations;
}

std::set<CheckedRange<uint64_t>> ModuleSnapshotEvergreen::ExtraMemoryRanges()
    const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  return std::set<CheckedRange<uint64_t>>();
}

std::vector<const UserMinidumpStream*>
ModuleSnapshotEvergreen::CustomMinidumpStreams() const {
  INITIALIZATION_STATE_DCHECK_VALID(initialized_);
  streams_.clear();

  std::vector<const UserMinidumpStream*> result;
  if (!crashpad_info_ || !process_memory_) {
    return result;
  }

  for (uint64_t cur = crashpad_info_->UserDataMinidumpStreamHead(); cur;) {
    internal::UserDataMinidumpStreamListEntry list_entry;
    if (!process_memory_->Read(cur, sizeof(list_entry), &list_entry)) {
      LOG(WARNING) << "could not read user data stream entry from " << name_;
      return result;
    }

    if (list_entry.size != 0) {
      auto memory = std::make_unique<internal::MemorySnapshotGeneric>();
      memory->Initialize(
          process_memory_, list_entry.base_address, list_entry.size);
      streams_.push_back(std::make_unique<UserMinidumpStream>(
          list_entry.stream_type, memory.release()));
      result.push_back(streams_.back().get());
    }

    cur = list_entry.next;
  }

  return result;
}

}  // namespace internal
}  // namespace crashpad
