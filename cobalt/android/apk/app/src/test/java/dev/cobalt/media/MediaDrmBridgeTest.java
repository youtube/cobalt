// Copyright 2026 The Cobalt Authors. All Rights Reserved.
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

package dev.cobalt.media;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import java.util.concurrent.atomic.AtomicInteger;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.annotation.Config;

/** Unit tests for {@link MediaDrmBridge}. */
@RunWith(RobolectricTestRunner.class)
@Config(manifest = Config.NONE)
public class MediaDrmBridgeTest {

  @Before
  public void setUp() {
    MediaDrmBridge.resetWidevineSupportCacheForTesting();
  }

  @After
  public void tearDown() {
    MediaDrmBridge.resetWidevineSupportCacheForTesting();
  }

  @Test
  public void testWidevineSupportPositiveResultIsCached() {
    AtomicInteger calls = new AtomicInteger();
    MediaDrmBridge.setCryptoSchemeSupportCheckerForTesting(
        uuid -> {
          calls.incrementAndGet();
          return true;
        });

    assertTrue(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertTrue(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertTrue(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertEquals(1, calls.get());
  }

  @Test
  public void testWidevineSupportNegativeResultIsNotCached() {
    AtomicInteger calls = new AtomicInteger();
    MediaDrmBridge.setCryptoSchemeSupportCheckerForTesting(uuid -> calls.incrementAndGet() >= 2);

    assertFalse(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertTrue(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertTrue(MediaDrmBridge.isWidevineCryptoSchemeSupported());
    assertEquals(2, calls.get());
  }

  @Test
  public void testCreateReturnsNullWhenWidevineUnsupported() {
    AtomicInteger calls = new AtomicInteger();
    MediaDrmBridge.setCryptoSchemeSupportCheckerForTesting(
        uuid -> {
          calls.incrementAndGet();
          return false;
        });

    assertNull(MediaDrmBridge.create("com.widevine.alpha", 1L));
    assertEquals(1, calls.get());
  }
}
