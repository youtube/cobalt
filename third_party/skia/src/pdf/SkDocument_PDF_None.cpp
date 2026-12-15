/*
 * Copyright 2015 Google Inc.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/docs/SkPDFDocument.h"

class SkPDFArray {};

sk_sp<SkDocument> SkPDF::MakeDocument(SkWStream*, const SkPDF::Metadata&) { return nullptr; }

void SkPDF::SetNodeId(SkCanvas* c, int n) {
    c->drawAnnotation({0, 0, 0, 0}, "PDF_Node_Key", SkData::MakeWithCopy(&n, sizeof(n)).get());
}

SkPDF::AttributeList::AttributeList() = default;

SkPDF::AttributeList::~AttributeList() = default;

// Cobalt: Stub out SkPDF::AttributeList and SkPDF::DateTime methods referenced
// by Chromium's printing/common/metafile_utils.cc so Cobalt can skip Skia PDF
// (skia_support_pdf = false) while enable_printing remains enabled on Linux.
// Drop any stubs below that upstream Skia adds in future rolls.
void SkPDF::AttributeList::appendInt(const char*, const char*, int) {}

void SkPDF::AttributeList::appendFloat(const char*, const char*, float) {}

void SkPDF::AttributeList::appendName(const char*, const char*, const char*) {}

void SkPDF::AttributeList::appendTextString(const char*, const char*, const char*) {}

void SkPDF::AttributeList::appendTextString(const char*, const char*, SkString) {}

void SkPDF::AttributeList::appendFloatArray(const char*, const char*, SkSpan<const float>) {}

void SkPDF::AttributeList::appendNodeIdArray(const char*, const char*, SkSpan<const int>) {}

void SkPDF::DateTime::toISO8601(SkString* dst) const {
    if (dst) {
        dst->reset();
    }
}
