// Copyright 2015 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "net/quic/quic_chromium_packet_reader.h"

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/metrics/histogram_macros.h"
#include "base/rand_util.h"
#include "base/task/single_thread_task_runner.h"
#include "net/base/features.h"
#include "net/base/net_errors.h"
#include "net/quic/address_utils.h"
#include "net/socket/diff_serv_code_point.h"
#include "net/third_party/quiche/src/quiche/quic/core/quic_clock.h"
#include "net/third_party/quiche/src/quiche/quic/core/quic_types.h"

#if BUILDFLAG(IS_COBALT)
#include "net/quic/platform/impl/quic_chromium_clock.h"
#include "net/socket/diff_serv_code_point.h"
#include "net/third_party/quiche/src/quiche/quic/core/quic_connection.h"

#ifdef UNSAFE_BUFFERS_BUILD
#pragma allow_unsafe_buffers
#endif
#endif

namespace net {

namespace {
// Add 1 because some of our UDP socket implementations do not read successfully
// when the packet length is equal to the read buffer size.
const size_t kReadBufferSize =
    static_cast<size_t>(quic::kMaxIncomingPacketSize + 1);

constexpr size_t kNumPacketsToRead = 32;
}  // namespace

#if BUILDFLAG(IS_COBALT)
bool QuicChromiumPacketReader::try_reading_multiple_packets_{true};

quic::QuicConnection* QuicChromiumPacketReader::Visitor::GetConnection() {
  return nullptr;
}
#endif

QuicChromiumPacketReader::QuicChromiumPacketReader(
    std::unique_ptr<DatagramClientSocket> socket,
    const quic::QuicClock* clock,
    Visitor* visitor,
    int yield_after_packets,
    quic::QuicTime::Delta yield_after_duration,
    const NetLogWithSource& net_log)
    : socket_(std::move(socket)),
      visitor_(visitor),
      use_read_multiple_(
          base::FeatureList::IsEnabled(features::kQuicUseReadMultiple)),
      clock_(clock),
      yield_after_packets_(yield_after_packets),
      yield_after_duration_(yield_after_duration),
      yield_after_(quic::QuicTime::Infinite()),
<<<<<<< HEAD
      read_buffer_(base::MakeRefCounted<IOBufferWithSize>(
          use_read_multiple_ ? kNumPacketsToRead * kReadBufferSize
                             : kReadBufferSize)),
=======
#if BUILDFLAG(IS_COBALT)
      // Lazily allocated on single-packet fallback in StartReading().
      read_buffer_(nullptr),
#else
      read_buffer_(base::MakeRefCounted<IOBufferWithSize>(kReadBufferSize)),
#endif
>>>>>>> parent of a17bb963ca6 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
      net_log_(net_log) {}

QuicChromiumPacketReader::~QuicChromiumPacketReader() = default;

<<<<<<< HEAD
// Do not start a new read if the reader is already busy (either waiting
// for a socket read to complete, or processing buffered packets from a
// previous batch). During these states, `read_pending_` remains true to
// protect `read_buffer_` from being overwritten and corrupting
// unprocessed packets in `pending_datagrams_`.
// We can safely return because when the pending read or processing
// completes, the loop will automatically resume and call StartReading()
// again.
void QuicChromiumPacketReader::StartReading() {
  if (read_pending_) {
    return;
  }
=======
#if BUILDFLAG(IS_COBALT)
int QuicChromiumPacketReader::StartReadingMultiplePackets() {
  // Packets handled here reuse the time read for the yield check.
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
  quic::QuicConnection::ScopedAckDeferrer ack_deferrer(
      visitor_->GetConnection());
  for (;;) {
if (read_pending_)
      return OK;

    if (num_packets_read_ == 0)
      yield_after_ = clock_->Now() + yield_after_duration_;

    CHECK(socket_);
    read_pending_ = true;
    int rv = socket_->ReadMultiplePackets(
        &read_results_, kReadBufferSize,
        base::BindOnce(&QuicChromiumPacketReader::OnReadMultiplePacketComplete,
                       weak_factory_.GetWeakPtr()));
    if (rv == ERR_NOT_IMPLEMENTED) {
      // The platform reports that ReadMultiplePackets is not implemented.
      if (read_results_.buffer) {
        read_results_.ReleaseBuffer();
      }
      read_pending_ = false;
      return rv;
    }

    UMA_HISTOGRAM_BOOLEAN("Net.QuicSession.AsyncRead", rv == ERR_IO_PENDING);
    if (rv == ERR_IO_PENDING) {
      if (read_results_.buffer) {
        read_results_.ReleaseBuffer();
      }
      num_packets_read_ = 0;
      return rv;
    }

    if (++num_packets_read_ > yield_after_packets_ ||
        clock_->Now() > yield_after_) {
      num_packets_read_ = 0;
      // Data was read, process it.
      // Schedule the work through the message loop to 1) prevent infinite
      // recursion and 2) avoid blocking the thread for too long.
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              &QuicChromiumPacketReader::OnReadMultiplePacketComplete,
              weak_factory_.GetWeakPtr(), rv));
    } else {
      if (!ProcessMultiplePacketReadResult(rv)) {
        return rv < 0 ? rv : OK;
      }
    }
  }
}

bool QuicChromiumPacketReader::ProcessMultiplePacketReadResult(int result) {
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
  // Move the batch out of |read_results_| before invoking the visitor so any
  // reentrant read or CloseSocket() cannot clobber it and the backing buffer is
  // always recycled on exit, even if OnPacket() destroys |this|.
  Socket::ReadPacketResults read_results = std::move(read_results_);
  read_pending_ = false;
  if (result <= 0 && net_log_.IsCapturing()) {
    net_log_.AddEventWithIntParams(NetLogEventType::QUIC_READ_ERROR,
                                   "net_error", result);
  }
  if (result == 0) {
    // 0-length UDP packets are legal but useless, ignore them.
    return true;
  }
  if (result == ERR_MSG_TOO_BIG) {
    // This indicates that we received a UDP packet larger than our receive
    // buffer, ignore it.
    return true;
  }
  if (result < 0) {
    // Report all other errors to the visitor.
    return visitor_->OnReadError(result, socket_.get());
  }

  // Since we only work on connected sockets, the local and peer address don't
  // change from packet to packet.
  IPEndPoint local_address;
  IPEndPoint peer_address;
  socket_->GetLocalAddress(&local_address);
  socket_->GetPeerAddress(&peer_address);
  quic::QuicSocketAddress quick_local_address =
      ToQuicSocketAddress(local_address);
  quic::QuicSocketAddress quick_peer_address =
      ToQuicSocketAddress(peer_address);

  auto self = weak_factory_.GetWeakPtr();
  struct Socket::ReadPacketResult* read_packet = read_results.packets;
  for (int p = 0; p < read_results.result; ++p, ++read_packet) {
    if (read_packet->result <= 0) {
      continue;
    }
    DscpAndEcn tos = TosToDscpAndEcn(read_packet->tos);
    quic::QuicEcnCodepoint ecn = static_cast<quic::QuicEcnCodepoint>(tos.ecn);
    quic::QuicReceivedPacket packet(
        read_packet->buffer, read_packet->result, clock_->ApproximateNow(),
        /*owns_buffer=*/false, /*ttl=*/0, /*ttl_valid=*/true,
        /*packet_headers=*/nullptr, /*headers_length=*/0,
        /*owns_header_buffer=*/false, ecn);
    if (!(visitor_->OnPacket(packet, quick_local_address, quick_peer_address) &&
          self)) {
      return false;
    }
  }

  // Retain the scratch buffer across back-to-back iterations of the burst-drain
  // loop so StartReadingMultiplePackets() skips pool acquire/release until the
  // burst drains (ERR_IO_PENDING) or the socket closes.
  if (!read_pending_ && !read_results_.buffer) {
    read_results.result = 0;
    read_results_ = std::move(read_results);
  }

  return true;
}

void QuicChromiumPacketReader::OnReadMultiplePacketComplete(int result) {
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
  quic::QuicConnection::ScopedAckDeferrer ack_deferrer(
      visitor_->GetConnection());
  if (ProcessMultiplePacketReadResult(result))
    StartReadingMultiplePackets();
}

#endif

void QuicChromiumPacketReader::StartReading() {
#if BUILDFLAG(IS_COBALT)
  // Packets handled here reuse the time read for the yield check.
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
  quic::QuicConnection::ScopedAckDeferrer ack_deferrer(
      visitor_->GetConnection());
  if (try_reading_multiple_packets_) {
    int rv = StartReadingMultiplePackets();
    if (rv == OK || rv == ERR_IO_PENDING) {
      // If there was no error, or a callback was scheduled, there is no need
      // to attempt single packet reading.
      return;
    }
    if (rv == ERR_NOT_IMPLEMENTED || rv == ERR_MSG_TOO_BIG) {
      // Remember that the platform reported that ReadMultiplePackets is not
      // implemented or is returning datagrams that are too large.
      try_reading_multiple_packets_ = false;
      read_results_.clear();
    } else {
      // Other errors (such as ERR_CONNECTION_REFUSED) were already delivered to
      // visitor_->OnReadError(), which may have closed the socket. Do not fall
      // through into single-packet Read() or lazily allocate read_buffer_.
      return;
    }
  }
#endif
>>>>>>> parent of a17bb963ca6 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)

  for (;;) {

    if (num_packets_read_ == 0)
      yield_after_ = clock_->Now() + yield_after_duration_;

    CHECK(socket_);
#if BUILDFLAG(IS_COBALT)
    if (!read_buffer_) {
      read_buffer_ = base::MakeRefCounted<IOBufferWithSize>(kReadBufferSize);
    }
#endif
    read_pending_ = true;

    if (use_read_multiple_) {
      auto result = socket_->ReadMultiple(
          read_buffer_.get(), read_buffer_->size(), kReadBufferSize,
          base::BindOnce(&QuicChromiumPacketReader::OnReadMultipleComplete,
                         weak_factory_.GetWeakPtr()));
      if (!result.has_value() && result.error() == ERR_IO_PENDING) {
        // If the read is pending, reset the packet read count since we are
        // yielding the thread. The read loop will resume when the asynchronous
        // callback (OnReadMultipleComplete) is triggered.
        num_packets_read_ = 0;
        return;
      }
      // The read completed synchronously (either successfully or with a
      // immediate error). Process the result.
      if (ProcessReadMultipleResult(std::move(result))) {
        // All packets from the synchronous read were processed successfully
        // without yielding. Loop again to perform another read.
        continue;
      }
      return;
    } else {
      int rv = socket_->Read(
          read_buffer_.get(), read_buffer_->size(),
          base::BindOnce(&QuicChromiumPacketReader::OnReadComplete,
                         weak_factory_.GetWeakPtr()));
      UMA_HISTOGRAM_BOOLEAN("Net.QuicSession.AsyncRead", rv == ERR_IO_PENDING);
      if (rv == ERR_IO_PENDING) {
        num_packets_read_ = 0;
        return;
      }

      if (ShouldYield()) {
        // Data was read, process it.
        // Schedule the work through the message loop to 1) prevent infinite
        // recursion and 2) avoid blocking the thread for too long.
        base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE, base::BindOnce(&QuicChromiumPacketReader::OnReadComplete,
                                      weak_factory_.GetWeakPtr(), rv));
        return;
      } else {
        if (!ProcessReadResult(rv)) {
          return;
        }
      }
    }
  }
}

void QuicChromiumPacketReader::CloseSocket() {
  socket_->Close();
#if BUILDFLAG(IS_COBALT)
  // Cancel any queued yielded read completions before releasing buffers so a
  // post-close task never dereferences cleared buffers or reads a closed fd.
  weak_factory_.InvalidateWeakPtrs();
  read_results_.ReleaseBuffer();
  read_buffer_.reset();
#endif
}

static_assert(static_cast<EcnCodePoint>(quic::ECN_NOT_ECT) == ECN_NOT_ECT &&
                  static_cast<EcnCodePoint>(quic::ECN_ECT1) == ECN_ECT1 &&
                  static_cast<EcnCodePoint>(quic::ECN_ECT0) == ECN_ECT0 &&
                  static_cast<EcnCodePoint>(quic::ECN_CE) == ECN_CE,
              "Mismatch ECN codepoint values");
bool QuicChromiumPacketReader::ProcessReadResult(int result) {
#if BUILDFLAG(IS_COBALT)
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
#endif
  read_pending_ = false;
  if (result <= 0 && net_log_.IsCapturing()) {
    net_log_.AddEventWithIntParams(NetLogEventType::QUIC_READ_ERROR,
                                   "net_error", result);
  }
  if (result == 0) {
    // 0-length UDP packets are legal but useless, ignore them.
    return true;
  }
  if (result == ERR_MSG_TOO_BIG) {
    // This indicates that we received a UDP packet larger than our receive
    // buffer, ignore it.
    return true;
  }
  if (result < 0) {
    // Report all other errors to the visitor.
    return visitor_->OnReadError(result, socket_.get());
  }

  DscpAndEcn tos = socket_->GetLastTos();
  quic::QuicEcnCodepoint ecn = static_cast<quic::QuicEcnCodepoint>(tos.ecn);
#if BUILDFLAG(IS_COBALT)
  // Keep the backing buffer alive across OnPacket() in case the visitor closes
  // the socket (which resets read_buffer_) or destroys |this|.
  scoped_refptr<IOBufferWithSize> read_buffer = read_buffer_;
  quic::QuicTime receipt_time = clock_->ApproximateNow();
#else
  quic::QuicTime receipt_time = clock_->Now();
#endif
  quic::QuicReceivedPacket packet(read_buffer_->data(), result, receipt_time,
                                  /*owns_buffer=*/false, /*ttl=*/0,
                                  /*ttl_valid=*/true,
                                  /*packet_headers=*/nullptr,
                                  /*headers_length=*/0,
                                  /*owns_header_buffer=*/false, ecn);
  IPEndPoint local_address;
  IPEndPoint peer_address;
  socket_->GetLocalAddress(&local_address);
  socket_->GetPeerAddress(&peer_address);
  auto self = weak_factory_.GetWeakPtr();
  // Notifies the visitor that |this| reader gets a new packet, which may delete
  // |this| if |this| is a connectivity probing reader.
  return visitor_->OnPacket(packet, ToQuicSocketAddress(local_address),
                            ToQuicSocketAddress(peer_address)) &&
         self;
}

bool QuicChromiumPacketReader::ShouldYield() {
  if (++num_packets_read_ > yield_after_packets_ ||
      clock_->Now() > yield_after_) {
    num_packets_read_ = 0;
    return true;
  }
  return false;
}

void QuicChromiumPacketReader::OnReadComplete(int result) {
#if BUILDFLAG(IS_COBALT)
  quic::QuicChromiumClock::ScopedApproximateNow approximate_now_scope;
  quic::QuicConnection::ScopedAckDeferrer ack_deferrer(
      visitor_->GetConnection());
#endif  // BUILDFLAG(IS_COBALT)
  if (ProcessReadResult(result)) {
    StartReading();
  }
}

void QuicChromiumPacketReader::OnReadMultipleComplete(
    base::expected<DatagramsMetadata, Error> result) {
  if (ProcessReadMultipleResult(std::move(result))) {
    StartReading();
  }
}

bool QuicChromiumPacketReader::ProcessReadMultipleResult(
    base::expected<DatagramsMetadata, Error> result) {
  if (!result.has_value()) {
    read_pending_ = false;
    int error = result.error();
    if (net_log_.IsCapturing()) {
      net_log_.AddEventWithIntParams(NetLogEventType::QUIC_READ_ERROR,
                                     "net_error", error);
    }
    // We must never continue reading if an error occurs. This is a deliberate
    // departure from the single-read path (where ERR_MSG_TOO_BIG is ignored).
    // In ReadMultiple, some packets might have been successfully read into the
    // buffer before the error was encountered (for example, if recvmmsg reads 3
    // packets successfully, but the 4th one is truncated, the socket returns a
    // single ERR_MSG_TOO_BIG error for the entire batch). If we were to ignore
    // this error and continue reading, the successfully read packets (1 to 3)
    // would be silently dropped.
    visitor_->OnReadError(error, socket_.get());
    return false;
  }

  auto& datagrams = result.value();
  CHECK(!datagrams.empty());

  if (base::ShouldRecordSubsampledMetric(0.1)) {
    UMA_HISTOGRAM_EXACT_LINEAR("Net.QuicSession.ReadMultipleNumPackets",
                               datagrams.size(), kNumPacketsToRead + 1);
  }

  for (auto& datagram : datagrams) {
    pending_datagrams_.push_back(std::move(datagram));
  }

  return ProcessPendingPackets();
}

bool QuicChromiumPacketReader::ProcessPendingPackets() {
  base::WeakPtr<QuicChromiumPacketReader> weak_this =
      weak_factory_.GetWeakPtr();
  while (!pending_datagrams_.empty()) {
    if (num_packets_read_ == 0) {
      yield_after_ = clock_->Now() + yield_after_duration_;
    }

    DatagramMetadata datagram = pending_datagrams_.front();
    pending_datagrams_.pop_front();
    if (!ProcessSingleDatagram(datagram)) {
      // If `this` was destroyed during packet processing (which can happen
      // if `visitor_->OnPacket()` triggers session teardown or connection
      // closure), we must return immediately to avoid a use-after-free
      // when accessing `pending_datagrams_` or other member variables.
      if (!weak_this) {
        return false;
      }
      pending_datagrams_.clear();
      return false;
    }

    if (ShouldYield()) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              &QuicChromiumPacketReader::ResumeProcessingPendingPackets,
              weak_factory_.GetWeakPtr()));
      return false;
    }
  }

  // Reached when all packets in the current batch have been processed.
  read_pending_ = false;
  return true;
}

void QuicChromiumPacketReader::ResumeProcessingPendingPackets() {
  if (ProcessPendingPackets()) {
    StartReading();
  }
}

bool QuicChromiumPacketReader::ProcessSingleDatagram(
    const DatagramMetadata& datagram) {
  // Skip empty datagrams but continue processing the rest of the batch.
  if (datagram.length == 0) {
    return true;
  }

  DscpAndEcn tos = TosToDscpAndEcn(datagram.tos);
  quic::QuicEcnCodepoint ecn = static_cast<quic::QuicEcnCodepoint>(tos.ecn);
  auto packet_span =
      read_buffer_->span().subspan(datagram.offset, datagram.length);
  quic::QuicReceivedPacket packet(
      reinterpret_cast<const char*>(packet_span.data()), datagram.length,
      clock_->Now(),
      /*owns_buffer=*/false, /*ttl=*/0, /*ttl_valid=*/true,
      /*packet_headers=*/nullptr, /*headers_length=*/0,
      /*owns_header_buffer=*/false, ecn);

  IPEndPoint local_address;
  IPEndPoint peer_address;
  socket_->GetLocalAddress(&local_address);
  socket_->GetPeerAddress(&peer_address);
  auto self = weak_factory_.GetWeakPtr();
  return visitor_->OnPacket(packet, ToQuicSocketAddress(local_address),
                            ToQuicSocketAddress(peer_address)) &&
         self;
}

}  // namespace net
