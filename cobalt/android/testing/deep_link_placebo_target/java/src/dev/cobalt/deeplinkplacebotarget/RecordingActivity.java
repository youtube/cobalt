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

package dev.cobalt.deeplinkplacebotarget;

import android.app.Activity;
import android.content.ContentValues;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * Records the intent that started it in {@link ReceivedIntentsProvider} and finishes right away, so
 * the launching app (Cobalt) comes back to the foreground.
 */
public abstract class RecordingActivity extends Activity {
  @Override
  protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);
    record(getIntent());
    finish();
  }

  @Override
  protected void onNewIntent(Intent intent) {
    super.onNewIntent(intent);
    record(intent);
    finish();
  }

  private void record(Intent intent) {
    ContentValues row = new ContentValues();
    row.put(ReceivedIntentsProvider.COLUMN_ACTIVITY, getClass().getSimpleName());
    row.put(ReceivedIntentsProvider.COLUMN_ACTION, String.valueOf(intent.getAction()));
    row.put(ReceivedIntentsProvider.COLUMN_DATA, String.valueOf(intent.getDataString()));
    List<String> categories =
        intent.getCategories() == null
            ? new ArrayList<>()
            : new ArrayList<>(intent.getCategories());
    Collections.sort(categories);
    row.put(ReceivedIntentsProvider.COLUMN_CATEGORIES, String.join(",", categories));
    row.put(ReceivedIntentsProvider.COLUMN_FLAGS, intent.getFlags());
    row.put(ReceivedIntentsProvider.COLUMN_HAS_SELECTOR, intent.getSelector() != null ? 1 : 0);
    List<String> extras = new ArrayList<>();
    Bundle bundle = intent.getExtras();
    if (bundle != null) {
      for (String key : bundle.keySet()) {
        Object value = bundle.get(key);
        // key:Type=value, so tests can tell typed extras (i.count=7) from strings.
        extras.add(
            key + ":" + (value == null ? "null" : value.getClass().getSimpleName()) + "=" + value);
      }
    }
    Collections.sort(extras);
    row.put(ReceivedIntentsProvider.COLUMN_EXTRAS, String.join(",", extras));
    Uri referrer = getReferrer();
    row.put(ReceivedIntentsProvider.COLUMN_REFERRER, referrer == null ? "" : referrer.toString());
    row.put(ReceivedIntentsProvider.COLUMN_TYPE, String.valueOf(intent.getType()));
    ReceivedIntentsProvider.add(row);
  }
}
