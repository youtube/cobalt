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

package dev.cobalt.coat;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.mockito.ArgumentMatchers.eq;
import static org.mockito.ArgumentMatchers.isNull;
import static org.mockito.Mockito.mock;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;
import static org.mockito.Mockito.when;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.app.Service;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.view.Surface;
import android.view.WindowManager;
import dev.cobalt.coat.CobaltService.ResponseToClient;
import dev.cobalt.media.VideoSurfaceView;
import dev.cobalt.media.VideoSurfaceViewJni;
import dev.cobalt.util.DisplayUtil;
import dev.cobalt.util.Holder;
import dev.cobalt.util.ProcessExitReasonHelper;
import dev.cobalt.util.SystemPropertiesHelper;
import java.lang.reflect.Method;
import java.util.Collections;
import java.util.SimpleTimeZone;
import java.util.TimeZone;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.After;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.Mock;
import org.mockito.junit.MockitoJUnit;
import org.mockito.junit.MockitoRule;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowLooper;
import org.robolectric.util.ReflectionHelpers;

/** Unit tests for BaseStarboardBridge. */
@RunWith(RobolectricTestRunner.class)
public class BaseStarboardBridgeTest {
  @Rule public final MockitoRule mocks = MockitoJUnit.rule();

  @Mock private BaseStarboardBridge.Natives mockNatives;
  @Mock private VideoSurfaceView.Natives mockVideoNatives;

  private Context context;
  private Holder<Activity> activityHolder;
  private Holder<Service> serviceHolder;
  private BaseStarboardBridge bridge;

  private static class TestLifecycleCobaltService extends CobaltService {
    int startOrResumeCount = 0;
    int suspendCount = 0;
    int stoppedCount = 0;
    int closeCount = 0;
    boolean returnInvalidState = false;

    @Override
    public void beforeStartOrResume() {
      startOrResumeCount++;
    }

    @Override
    public void beforeSuspend() {
      suspendCount++;
    }

    @Override
    public void afterStopped() {
      stoppedCount++;
    }

    @Override
    public ResponseToClient receiveFromClient(byte[] data) {
      ResponseToClient response = new ResponseToClient();
      response.invalidState = returnInvalidState;
      response.data = data;
      return response;
    }

    @Override
    public void close() {
      closeCount++;
    }
  }

  @Before
  public void setUp() {
    BaseStarboardBridge.setActivityLifecycleCoordinationEnabledForTesting(true);
    BaseStarboardBridgeJni.setInstanceForTesting(mockNatives);
    VideoSurfaceViewJni.setInstanceForTesting(mockVideoNatives);
    ProcessExitReasonHelper.setActivityManagerForTesting(null);
    BaseStarboardBridge.setWasLowMemoryKilledForTesting(null);
    context = RuntimeEnvironment.getApplication();

    activityHolder = new Holder<>();
    serviceHolder = new Holder<>();
    bridge =
        new BaseStarboardBridge(
            context, activityHolder, serviceHolder, new String[] {"--test"}, "") {};
  }

  @After
  public void tearDown() {
    BaseStarboardBridge.setActivityLifecycleCoordinationEnabledForTesting(null);
    BaseStarboardBridgeJni.setInstanceForTesting(null);
    VideoSurfaceViewJni.setInstanceForTesting(null);
    BaseStarboardBridge.setInstanceForTesting(null);
    BaseStarboardBridge.setWasLowMemoryKilledForTesting(null);
    ProcessExitReasonHelper.setActivityManagerForTesting(null);
  }

  @Test
  public void openCobaltService_multipleInstancesSameName_storedByHandle() {
    final TestLifecycleCobaltService service1 = new TestLifecycleCobaltService();
    final TestLifecycleCobaltService service2 = new TestLifecycleCobaltService();

    bridge.registerCobaltService(
        new CobaltService.Factory() {
          private int createCount = 0;

          @Override
          public CobaltService createCobaltService(long nativeService) {
            createCount++;
            return createCount == 1 ? service1 : service2;
          }

          @Override
          public String getServiceName() {
            return "testService";
          }
        });

    CobaltService opened1 = bridge.openCobaltService(101L, "testService");
    CobaltService opened2 = bridge.openCobaltService(102L, "testService");

    assertEquals(service1, opened1);
    assertEquals(service2, opened2);
    assertEquals(101L, service1.getNativeService());
    assertEquals(102L, service2.getNativeService());

    // Close only the first instance
    bridge.closeCobaltService(101L);
    assertEquals(1, service1.stoppedCount);
    assertEquals(1, service1.closeCount);
    assertEquals(0, service2.closeCount);

    // Close the second instance
    bridge.closeCobaltService(102L);
    assertEquals(1, service2.stoppedCount);
    assertEquals(1, service2.closeCount);
  }

  @Test
  public void overlappingActivities_gatingBeforeStartAndSuspend() {
    final TestLifecycleCobaltService service = new TestLifecycleCobaltService();
    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            return service;
          }

          @Override
          public String getServiceName() {
            return "lifecycleService";
          }
        });

    bridge.openCobaltService(201L, "lifecycleService");

    Activity activity1 = mock(Activity.class);
    Activity activity2 = mock(Activity.class);

    bridge.onActivityCreate(activity1);
    assertTrue(bridge.hasLiveActivities());

    // Activity 1 starts: 0 -> 1 transition
    bridge.onActivityStart(activity1);
    assertTrue(bridge.hasStartedActivities());
    assertEquals(1, service.startOrResumeCount);

    bridge.onActivityCreate(activity2);

    // Activity 2 starts: 1 -> 2 transition (should NOT call beforeStartOrResume again)
    bridge.onActivityStart(activity2);
    assertEquals(1, service.startOrResumeCount);

    // Activity 1 stops: 2 -> 1 transition (should NOT call beforeSuspend)
    bridge.onActivityStop(activity1);
    assertTrue(bridge.hasStartedActivities());
    assertEquals(0, service.suspendCount);

    // Activity 1 destroyed: activity 2 is still live, services must NOT be torn down
    bridge.onActivityDestroy(activity1);
    assertTrue(bridge.hasLiveActivities());
    assertNotNull(bridge.getOpenedCobaltService("lifecycleService"));
    assertEquals(0, service.closeCount);

    // Activity 2 stops: 1 -> 0 transition (should call beforeSuspend)
    bridge.onActivityStop(activity2);
    assertFalse(bridge.hasStartedActivities());
    assertEquals(1, service.suspendCount);

    // Activity 2 destroyed: all activities gone; safety net force-cleans remaining services
    bridge.onActivityDestroy(activity2);
    assertFalse(bridge.hasLiveActivities());
    assertNull(bridge.getOpenedCobaltService("lifecycleService"));
    assertEquals(1, service.closeCount);
  }

  @Test
  public void sendToCobaltService_invalidState_closesServiceByHandle() {
    final TestLifecycleCobaltService service = new TestLifecycleCobaltService();
    service.returnInvalidState = true;

    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            return service;
          }

          @Override
          public String getServiceName() {
            return "invalidTestService";
          }
        });

    bridge.openCobaltService(301L, "invalidTestService");
    byte[] response = bridge.sendToCobaltService("invalidTestService", new byte[] {1, 2, 3});

    assertNull(response);
    assertEquals(1, service.closeCount);
    assertNull(bridge.getOpenedCobaltService("invalidTestService"));
  }

  @Test
  public void unregisterCobaltService_removesFactory() {
    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            return new TestLifecycleCobaltService();
          }

          @Override
          public String getServiceName() {
            return "removableService";
          }
        });

    assertTrue(bridge.hasCobaltService("removableService"));
    bridge.unregisterCobaltService("removableService");
    assertFalse(bridge.hasCobaltService("removableService"));
  }

  @Test
  public void onVideoSurfaceCreated_setsSurfaceAndNotifiesNative() {
    Surface surface = mock(Surface.class);

    bridge.onVideoSurfaceCreated(surface);

    assertEquals(surface, bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(surface);
  }

  @Test
  public void onVideoSurfaceDestroyed_activeSurface_resetsSurfaceAndNotifiesNull() {
    Surface surface = mock(Surface.class);

    bridge.onVideoSurfaceCreated(surface);
    bridge.onVideoSurfaceDestroyed(surface);

    assertNull(bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(null);
  }

  @Test
  public void onVideoSurfaceDestroyed_staleSurfaceFromPreviousActivity_ignored() {
    Surface surface1 = mock(Surface.class);
    Surface surface2 = mock(Surface.class);

    bridge.onVideoSurfaceCreated(surface1);
    bridge.onVideoSurfaceCreated(surface2);
    assertEquals(surface2, bridge.getVideoSurface());

    // Stale surface destruction should be ignored
    bridge.onVideoSurfaceDestroyed(surface1);

    assertEquals(surface2, bridge.getVideoSurface());
    verify(mockVideoNatives, never()).onVideoSurfaceChanged(null);
  }

  @Test
  public void onActivityDestroy_lastActivityDestroyed_cleansUpVideoSurface() {
    Activity activity = mock(Activity.class);
    Surface surface = mock(Surface.class);

    bridge.onActivityCreate(activity);
    bridge.onVideoSurfaceCreated(surface);
    assertEquals(surface, bridge.getVideoSurface());

    bridge.onActivityDestroy(activity);

    assertNull(bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(null);
  }

  @Test
  public void onActivityDestroy_otherActivityStillLive_preservesActiveVideoSurface() {
    Activity activity1 = mock(Activity.class);
    Activity activity2 = mock(Activity.class);
    Surface surface2 = mock(Surface.class);

    bridge.onActivityCreate(activity1);
    bridge.onActivityCreate(activity2);
    bridge.onVideoSurfaceCreated(surface2);

    bridge.onActivityDestroy(activity1);

    assertEquals(surface2, bridge.getVideoSurface());
    verify(mockVideoNatives, never()).onVideoSurfaceChanged(null);
  }

  @Test
  public void videoSurface_withoutCoordinationSwitch_notifiesNullOnStaleDestroy() {
    BaseStarboardBridge.setActivityLifecycleCoordinationEnabledForTesting(false);
    Surface surface1 = mock(Surface.class);
    Surface surface2 = mock(Surface.class);

    bridge.onVideoSurfaceCreated(surface1);
    assertEquals(surface1, bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(surface1);

    bridge.onVideoSurfaceCreated(surface2);
    assertEquals(surface2, bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(surface2);

    // When coordination is disabled (legacy), destroying surface1 resets surface and notifies JNI
    // null
    bridge.onVideoSurfaceDestroyed(surface1);
    assertNull(bridge.getVideoSurface());
    verify(mockVideoNatives).onVideoSurfaceChanged(null);
  }

  @Test
  public void activityLifecycle_withoutCoordinationSwitch_callsResumeAndSuspendOnEveryActivity() {
    BaseStarboardBridge.setActivityLifecycleCoordinationEnabledForTesting(false);
    final TestLifecycleCobaltService service = new TestLifecycleCobaltService();
    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            return service;
          }

          @Override
          public String getServiceName() {
            return "test-service";
          }
        });
    bridge.openCobaltService(1001L, "test-service");

    Activity act1 = mock(Activity.class);
    Activity act2 = mock(Activity.class);

    bridge.onActivityStart(act1);
    assertEquals(1, service.startOrResumeCount);

    // When coordination is disabled, starting act2 immediately calls beforeStartOrResume again
    bridge.onActivityStart(act2);
    assertEquals(2, service.startOrResumeCount);

    // When coordination is disabled, stopping act1 immediately calls beforeSuspend even though act2
    // is active
    bridge.onActivityStop(act1);
    assertEquals(1, service.suspendCount);

    // In legacy mode, destroying act1 while act2 is in mActivityHolder skips closeAllCobaltService
    bridge.onActivityDestroy(act1);
    assertEquals(0, service.closeCount);
    assertNotNull(bridge.getOpenedCobaltService("test-service"));

    // When act2 stops and destroys, services are closed
    bridge.onActivityStop(act2);
    bridge.onActivityDestroy(act2);
    assertEquals(1, service.closeCount);
    assertNull(bridge.getOpenedCobaltService("test-service"));
  }

  @Test
  public void getOpenedCobaltService_nullServiceName_returnsNull() {
    assertNull(bridge.getOpenedCobaltService(null));
  }

  @Test
  public void sendToCobaltService_nullResponse_closesServiceAndReturnsNull() {
    final TestLifecycleCobaltService nullResponseService =
        new TestLifecycleCobaltService() {
          @Override
          public ResponseToClient receiveFromClient(byte[] data) {
            return null;
          }
        };

    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            return nullResponseService;
          }

          @Override
          public String getServiceName() {
            return "nullResponseService";
          }
        });

    bridge.openCobaltService(401L, "nullResponseService");
    byte[] result = bridge.sendToCobaltService("nullResponseService", new byte[] {1});

    assertNull(result);
    assertNull(bridge.getOpenedCobaltService("nullResponseService"));
  }

  @Test
  public void getWasLowMemoryKilled_testingOverride() {
    BaseStarboardBridge.setWasLowMemoryKilledForTesting(true);
    assertTrue(bridge.getWasLowMemoryKilled());

    BaseStarboardBridge.setWasLowMemoryKilledForTesting(false);
    assertFalse(bridge.getWasLowMemoryKilled());
  }

  @Test
  @Config(sdk = Build.VERSION_CODES.R)
  public void getWasLowMemoryKilled_fromActivityManager_lowMemory() {
    ActivityManager am = mock(ActivityManager.class);
    ApplicationExitInfo info = mock(ApplicationExitInfo.class);
    when(info.getReason()).thenReturn(ApplicationExitInfo.REASON_LOW_MEMORY);
    when(am.getHistoricalProcessExitReasons(isNull(), eq(0), eq(1)))
        .thenReturn(Collections.singletonList(info));
    ProcessExitReasonHelper.setActivityManagerForTesting(am);

    assertTrue(bridge.getWasLowMemoryKilled());
  }

  @Test
  public void addActivePlayer_multiplePlayers_keepsScreenOnUntilAllRemoved() {
    Activity activity = startActivity();
    assertFalse(isKeepScreenOnSet(activity));

    bridge.addActivePlayer(1L);
    bridge.addActivePlayer(2L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity));

    bridge.removeActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity));

    bridge.removeActivePlayer(2L);
    ShadowLooper.idleMainLooper();
    assertFalse(isKeepScreenOnSet(activity));
  }

  @Test
  public void addAndRemoveActivePlayer_repeatedCalls_areIdempotent() {
    Activity activity = startActivity();

    // The playback rate of a player can be set to a positive value multiple times, e.g. after each
    // seek or when the playback rate changes.
    bridge.addActivePlayer(1L);
    bridge.addActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity));

    bridge.removeActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertFalse(isKeepScreenOnSet(activity));

    // A player is removed both when it's paused and when it's destroyed. The second removal must
    // not affect other players.
    bridge.addActivePlayer(2L);
    bridge.removeActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity));
  }

  @Test
  public void onActivityStart_playbackChangedWhileStopped_appliesLatestState() {
    // A player starts playing before any activity is started.
    bridge.addActivePlayer(1L);
    ShadowLooper.idleMainLooper();

    Activity activity = startActivity();
    assertTrue(isKeepScreenOnSet(activity));

    // Playback stops while the activity is stopped.
    bridge.onActivityStop(activity);
    bridge.removeActivePlayer(1L);
    ShadowLooper.idleMainLooper();

    bridge.onActivityStart(activity);
    assertFalse(isKeepScreenOnSet(activity));
  }

  @Test
  public void onActivityStart_recreatedActivity_reappliesKeepScreenOn() {
    Activity activity1 = startActivity();
    bridge.addActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity1));

    // During recreation, the new activity is started before the old one is stopped and destroyed.
    Activity activity2 = startActivity();
    bridge.onActivityStop(activity1);
    bridge.onActivityDestroy(activity1);
    ShadowLooper.idleMainLooper();
    assertFalse(isKeepScreenOnSet(activity1));
    assertTrue(isKeepScreenOnSet(activity2));
  }

  @Test
  public void onActivityStop_playerStillPlaying_clearsKeepScreenOnUntilStarted() {
    Activity activity = startActivity();
    bridge.addActivePlayer(1L);
    ShadowLooper.idleMainLooper();
    assertTrue(isKeepScreenOnSet(activity));

    bridge.onActivityStop(activity);
    assertFalse(isKeepScreenOnSet(activity));

    bridge.onActivityStart(activity);
    assertTrue(isKeepScreenOnSet(activity));
  }

  @Test
  public void captionSettingsChangeListener_lifecycleAndCallbacksForwardToNative() {
    Activity activity = mock(Activity.class);
    bridge.onActivityCreate(activity);

    // Starting before applicationStarted() registers the listener but does not call native yet.
    bridge.onActivityStart(activity);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    verify(mockNatives, never()).sendCaptionSettingsChangedEvent();

    // Once native applicationStarted() is signaled, all CaptioningChangeListener callbacks forward.
    bridge.applicationStarted();
    bridge.mCaptioningChangeListener.onEnabledChanged(true);
    bridge.mCaptioningChangeListener.onUserStyleChanged(null);
    bridge.mCaptioningChangeListener.onFontScaleChanged(1.5f);
    verify(mockNatives, times(3)).sendCaptionSettingsChangedEvent();

    // Stopping the activity unregisters the listener; re-starting syncs current state immediately.
    bridge.onActivityStop(activity);
    assertFalse(bridge.isCaptionListenerRegisteredForTesting());

    bridge.onActivityStart(activity);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    verify(mockNatives, times(4)).sendCaptionSettingsChangedEvent();

    // After applicationStopping(), callbacks no longer forward to native.
    bridge.applicationStopping();
    bridge.mCaptioningChangeListener.onEnabledChanged(false);
    verify(mockNatives, times(4)).sendCaptionSettingsChangedEvent();
  }

  @Test
  public void captionSettingsChangeListener_overlappingActivities_preservesRegistration() {
    Activity activity1 = mock(Activity.class);
    Activity activity2 = mock(Activity.class);
    bridge.applicationStarted();

    bridge.onActivityCreate(activity1);
    bridge.onActivityStart(activity1);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    verify(mockNatives, times(1)).sendCaptionSettingsChangedEvent();

    // Starting activity2 while activity1 is active keeps listener registered without duplicate
    // sync.
    bridge.onActivityCreate(activity2);
    bridge.onActivityStart(activity2);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    verify(mockNatives, times(1)).sendCaptionSettingsChangedEvent();

    // Stopping stale activity1 while activity2 is active keeps listener registered.
    bridge.onActivityStop(activity1);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());

    // Stopping activity2 unregisters listener.
    bridge.onActivityStop(activity2);
    assertFalse(bridge.isCaptionListenerRegisteredForTesting());

    // Also verify legacy mode (without coordination switch) ignores stale activity onStop.
    BaseStarboardBridge.setActivityLifecycleCoordinationEnabledForTesting(false);
    bridge.onActivityStart(activity1);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    bridge.onActivityStart(activity2);
    bridge.onActivityStop(activity1);
    assertTrue(bridge.isCaptionListenerRegisteredForTesting());
    bridge.onActivityStop(activity2);
    assertFalse(bridge.isCaptionListenerRegisteredForTesting());
  }

  @Test
  public void openCobaltService_onBackgroundLooper_routesLifecycleCallbacksToServiceLooper()
      throws Exception {
    HandlerThread serviceThread = new HandlerThread("CobaltPlatformServiceTest");
    serviceThread.start();
    try {
      Looper serviceLooper = serviceThread.getLooper();
      Handler serviceHandler = new Handler(serviceLooper);
      AtomicReference<Looper> resumeLooper = new AtomicReference<>();
      AtomicReference<Looper> suspendLooper = new AtomicReference<>();
      AtomicReference<Looper> closeLooper = new AtomicReference<>();

      final TestLifecycleCobaltService service =
          new TestLifecycleCobaltService() {
            @Override
            public void beforeStartOrResume() {
              super.beforeStartOrResume();
              resumeLooper.set(Looper.myLooper());
            }

            @Override
            public void beforeSuspend() {
              super.beforeSuspend();
              suspendLooper.set(Looper.myLooper());
            }

            @Override
            public void close() {
              super.close();
              closeLooper.set(Looper.myLooper());
            }
          };

      bridge.registerCobaltService(
          new CobaltService.Factory() {
            @Override
            public CobaltService createCobaltService(long nativeService) {
              return service;
            }

            @Override
            public String getServiceName() {
              return "bgService";
            }
          });

      serviceHandler.post(() -> bridge.openCobaltService(501L, "bgService"));
      Shadows.shadowOf(serviceLooper).idle();

      Activity activity = mock(Activity.class);
      bridge.onActivityCreate(activity);
      bridge.onActivityStart(activity);
      Shadows.shadowOf(serviceLooper).idle();
      assertEquals(1, service.startOrResumeCount);
      assertEquals(serviceLooper, resumeLooper.get());

      bridge.onActivityStop(activity);
      Shadows.shadowOf(serviceLooper).idle();
      assertEquals(1, service.suspendCount);
      assertEquals(serviceLooper, suspendLooper.get());

      // Calling closeAllCobaltService() (e.g. from H5vccSystemImpl teardown) followed by
      // onActivityDestroy() must maintain service thread execution without falling back to UI
      // thread.
      bridge.closeAllCobaltService();
      bridge.onActivityDestroy(activity);
      Shadows.shadowOf(serviceLooper).idle();
      assertEquals(1, service.closeCount);
      assertEquals(serviceLooper, closeLooper.get());
    } finally {
      serviceThread.quitSafely();
      serviceThread.join(5000);
    }
  }

  @Test
  public void openCobaltService_updatesServiceHandlerWhenLooperChangesOrQuits() throws Exception {
    HandlerThread serviceThread1 = new HandlerThread("CobaltPlatformServiceTest1");
    HandlerThread serviceThread2 = new HandlerThread("CobaltPlatformServiceTest2");
    serviceThread1.start();
    serviceThread2.start();
    try {
      Looper looper1 = serviceThread1.getLooper();
      Looper looper2 = serviceThread2.getLooper();
      Handler handler1 = new Handler(looper1);
      Handler handler2 = new Handler(looper2);
      AtomicReference<Looper> resumeLooper = new AtomicReference<>();

      final TestLifecycleCobaltService service1 = new TestLifecycleCobaltService();
      final TestLifecycleCobaltService service2 =
          new TestLifecycleCobaltService() {
            @Override
            public void beforeStartOrResume() {
              super.beforeStartOrResume();
              resumeLooper.set(Looper.myLooper());
            }

            @Override
            public void beforeSuspend() {
              super.beforeSuspend();
              throw new RuntimeException("simulated beforeSuspend failure");
            }
          };

      bridge.registerCobaltService(
          new CobaltService.Factory() {
            @Override
            public CobaltService createCobaltService(long nativeService) {
              return nativeService == 601L ? service1 : service2;
            }

            @Override
            public String getServiceName() {
              return "switchService";
            }
          });

      // Open service1 on looper1 and service2 on looper2 simultaneously, then close service1.
      handler1.post(() -> bridge.openCobaltService(601L, "switchService"));
      Shadows.shadowOf(looper1).idle();
      handler2.post(() -> bridge.openCobaltService(602L, "switchService"));
      Shadows.shadowOf(looper2).idle();

      Activity activity = mock(Activity.class);
      bridge.onActivityCreate(activity);
      bridge.onActivityStart(activity);
      Shadows.shadowOf(looper1).idle();
      Shadows.shadowOf(looper2).idle();
      assertEquals(1, service1.startOrResumeCount);
      assertEquals(1, service2.startOrResumeCount);
      assertEquals(looper2, resumeLooper.get());

      handler1.post(() -> bridge.closeCobaltService(601L));
      Shadows.shadowOf(looper1).idle();
      assertEquals(1, service1.closeCount);

      // Verify beforeSuspend catches exceptions on the background service looper.
      bridge.onActivityStop(activity);
      Shadows.shadowOf(looper2).idle();
      assertEquals(1, service2.suspendCount);

      // Quit looper2 before onActivityDestroy and verify closeAllCobaltService falls back
      // synchronously when handler.post returns false.
      serviceThread2.quitSafely();
      serviceThread2.join(5000);
      bridge.onActivityDestroy(activity);
      assertEquals(1, service2.closeCount);
    } finally {
      serviceThread1.quitSafely();
      serviceThread1.join(5000);
      serviceThread2.quitSafely();
      serviceThread2.join(5000);
    }
  }

  private void runLifecycleDuringSlowOpen(
      Runnable lifecycleAction,
      TestLifecycleCobaltService service,
      CountDownLatch factoryEntered,
      CountDownLatch releaseFactory,
      Looper serviceLooper)
      throws Exception {
    Handler serviceHandler = new Handler(serviceLooper);
    bridge.registerCobaltService(
        new CobaltService.Factory() {
          @Override
          public CobaltService createCobaltService(long nativeService) {
            factoryEntered.countDown();
            try {
              assertTrue(releaseFactory.await(5, TimeUnit.SECONDS));
            } catch (InterruptedException e) {
              Thread.currentThread().interrupt();
              throw new RuntimeException(e);
            }
            return service;
          }

          @Override
          public String getServiceName() {
            return "slowService";
          }
        });

    serviceHandler.post(() -> bridge.openCobaltService(701L, "slowService"));
    Thread driver = new Thread(() -> Shadows.shadowOf(serviceLooper).idle());
    driver.start();
    try {
      assertTrue(factoryEntered.await(5, TimeUnit.SECONDS));
      lifecycleAction.run();
    } finally {
      releaseFactory.countDown();
      driver.join(5000);
    }
    assertFalse(driver.isAlive());
    Shadows.shadowOf(serviceLooper).idle();
  }

  @Test
  public void openCobaltService_onActivityStopWhileOpening_queuesSuspendOnServiceLooper()
      throws Exception {
    HandlerThread serviceThread = new HandlerThread("CobaltPlatformServiceSuspendRaceTest");
    serviceThread.start();
    try {
      Looper serviceLooper = serviceThread.getLooper();
      AtomicReference<Looper> suspendLooper = new AtomicReference<>();
      TestLifecycleCobaltService service =
          new TestLifecycleCobaltService() {
            @Override
            public void beforeSuspend() {
              super.beforeSuspend();
              suspendLooper.set(Looper.myLooper());
            }
          };
      Activity activity = mock(Activity.class);
      bridge.onActivityCreate(activity);
      bridge.onActivityStart(activity);

      runLifecycleDuringSlowOpen(
          () -> bridge.onActivityStop(activity),
          service,
          new CountDownLatch(1),
          new CountDownLatch(1),
          serviceLooper);

      assertEquals(1, service.suspendCount);
      assertEquals(serviceLooper, suspendLooper.get());
    } finally {
      serviceThread.quitSafely();
      serviceThread.join(5000);
    }
  }

  @Test
  public void openCobaltService_onActivityStartWhileOpening_queuesResumeOnServiceLooper()
      throws Exception {
    HandlerThread serviceThread = new HandlerThread("CobaltPlatformServiceResumeRaceTest");
    serviceThread.start();
    try {
      Looper serviceLooper = serviceThread.getLooper();
      AtomicReference<Looper> resumeLooper = new AtomicReference<>();
      TestLifecycleCobaltService service =
          new TestLifecycleCobaltService() {
            @Override
            public void beforeStartOrResume() {
              super.beforeStartOrResume();
              resumeLooper.set(Looper.myLooper());
            }
          };
      Activity activity = mock(Activity.class);
      bridge.onActivityCreate(activity);

      runLifecycleDuringSlowOpen(
          () -> bridge.onActivityStart(activity),
          service,
          new CountDownLatch(1),
          new CountDownLatch(1),
          serviceLooper);

      assertEquals(1, service.startOrResumeCount);
      assertEquals(serviceLooper, resumeLooper.get());
    } finally {
      serviceThread.quitSafely();
      serviceThread.join(5000);
    }
  }

  @Test
  public void openCobaltService_closeAllWhileOpening_queuesCloseOnServiceLooper() throws Exception {
    HandlerThread serviceThread = new HandlerThread("CobaltPlatformServiceCloseRaceTest");
    serviceThread.start();
    try {
      Looper serviceLooper = serviceThread.getLooper();
      AtomicReference<Looper> closeLooper = new AtomicReference<>();
      TestLifecycleCobaltService service =
          new TestLifecycleCobaltService() {
            @Override
            public void close() {
              super.close();
              closeLooper.set(Looper.myLooper());
            }
          };

      runLifecycleDuringSlowOpen(
          () -> bridge.closeAllCobaltService(),
          service,
          new CountDownLatch(1),
          new CountDownLatch(1),
          serviceLooper);

      assertEquals(1, service.closeCount);
      assertEquals(serviceLooper, closeLooper.get());
    } finally {
      serviceThread.quitSafely();
      serviceThread.join(5000);
    }
  }

  @Test
  public void openCobaltService_onActivityDestroyWhileOpening_queuesCloseOnServiceLooper()
      throws Exception {
    HandlerThread serviceThread = new HandlerThread("CobaltPlatformServiceDestroyRaceTest");
    serviceThread.start();
    try {
      Looper serviceLooper = serviceThread.getLooper();
      AtomicReference<Looper> closeLooper = new AtomicReference<>();
      TestLifecycleCobaltService service =
          new TestLifecycleCobaltService() {
            @Override
            public void close() {
              super.close();
              closeLooper.set(Looper.myLooper());
            }
          };
      Activity activity = mock(Activity.class);
      bridge.onActivityCreate(activity);

      runLifecycleDuringSlowOpen(
          () -> bridge.onActivityDestroy(activity),
          service,
          new CountDownLatch(1),
          new CountDownLatch(1),
          serviceLooper);

      assertEquals(1, service.closeCount);
      assertEquals(serviceLooper, closeLooper.get());
    } finally {
      serviceThread.quitSafely();
      serviceThread.join(5000);
    }
  }

  // Verifies that when an Android device (API < 36) is configured with a legacy
  // timezone alias, a renamed modern IANA zone, or an unmapped/custom timezone,
  // Cobalt reports a standard IANA identifier without downgrading modern zone
  // names or dropping unmapped fallback IDs.
  @Test
  @Config(sdk = Build.VERSION_CODES.VANILLA_ICE_CREAM)
  public void getTimeZoneId_mapsLegacyAliasesAndPreservesModernIanaIds() {
    TimeZone originalTimeZone = TimeZone.getDefault();
    try {
      TimeZone.setDefault(TimeZone.getTimeZone("US/Pacific"));
      assertEquals("America/Los_Angeles", bridge.getTimeZoneId());

      TimeZone.setDefault(TimeZone.getTimeZone("UTC"));
      assertEquals("Etc/UTC", bridge.getTimeZoneId());

      // Modern IANA IDs must not be downgraded to older CLDR canonical IDs.
      TimeZone.setDefault(TimeZone.getTimeZone("Asia/Kolkata"));
      assertEquals("Asia/Kolkata", bridge.getTimeZoneId());

      TimeZone.setDefault(TimeZone.getTimeZone("Europe/Kyiv"));
      assertEquals("Europe/Kyiv", bridge.getTimeZoneId());

      // Custom offset and unrecognized IDs fall back to the original ID rather than null.
      TimeZone.setDefault(TimeZone.getTimeZone("GMT+05:30"));
      assertEquals("GMT+05:30", bridge.getTimeZoneId());

      TimeZone.setDefault(new SimpleTimeZone(0, "Bogus"));
      assertEquals("Bogus", bridge.getTimeZoneId());
    } finally {
      TimeZone.setDefault(originalTimeZone);
    }
  }

  public static String fakeSysDisplaySizeProperty(String property) {
    return "sys.display-size".equals(property) ? "3840x2160" : null;
  }

  @Test
  public void getScreenDiagonal_usesDisplayMetricsSizeEvenWhenSysDisplaySizeIsSet()
      throws Exception {
    DisplayMetrics originalMetrics =
        ReflectionHelpers.getStaticField(DisplayUtil.class, "sCachedDisplayMetrics");
    Method originalGetStringMethod =
        ReflectionHelpers.getStaticField(SystemPropertiesHelper.class, "sGetStringMethod");
    DisplayMetrics metrics = new DisplayMetrics();
    metrics.widthPixels = 1920;
    metrics.heightPixels = 1080;
    metrics.xdpi = 40.34f;
    metrics.ydpi = 40.34f;
    try {
      ReflectionHelpers.setStaticField(DisplayUtil.class, "sCachedDisplayMetrics", metrics);
      ReflectionHelpers.setStaticField(
          SystemPropertiesHelper.class,
          "sGetStringMethod",
          BaseStarboardBridgeTest.class.getMethod("fakeSysDisplaySizeProperty", String.class));

      assertEquals(new android.util.Size(3840, 2160), DisplayUtil.getSystemDisplaySize());
      double expectedDiagonal =
          Math.hypot(1920.0 / (double) metrics.xdpi, 1080.0 / (double) metrics.ydpi);
      assertEquals(expectedDiagonal, bridge.getScreenDiagonal(), 0.01);
    } finally {
      ReflectionHelpers.setStaticField(
          SystemPropertiesHelper.class, "sGetStringMethod", originalGetStringMethod);
      ReflectionHelpers.setStaticField(DisplayUtil.class, "sCachedDisplayMetrics", originalMetrics);
    }
  }

  @Test
  public void getScreenDiagonal_invalidDpiReturnsZero() {
    DisplayMetrics originalMetrics =
        ReflectionHelpers.getStaticField(DisplayUtil.class, "sCachedDisplayMetrics");
    DisplayMetrics metrics = new DisplayMetrics();
    metrics.widthPixels = 1920;
    metrics.heightPixels = 1080;
    metrics.xdpi = 0.0f;
    metrics.ydpi = 40.34f;
    try {
      ReflectionHelpers.setStaticField(DisplayUtil.class, "sCachedDisplayMetrics", metrics);
      assertEquals(0.0, bridge.getScreenDiagonal(), 0.0);
    } finally {
      ReflectionHelpers.setStaticField(DisplayUtil.class, "sCachedDisplayMetrics", originalMetrics);
    }
  }

  private Activity startActivity() {
    Activity activity = Robolectric.buildActivity(Activity.class).create().get();
    bridge.onActivityCreate(activity);
    bridge.onActivityStart(activity);
    return activity;
  }

  private static boolean isKeepScreenOnSet(Activity activity) {
    return (activity.getWindow().getAttributes().flags
            & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        != 0;
  }
}
