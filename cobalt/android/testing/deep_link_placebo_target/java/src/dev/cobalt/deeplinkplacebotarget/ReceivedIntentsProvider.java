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

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import java.util.ArrayList;
import java.util.List;

/**
 * In-memory log of the intents the placebo activities received, readable at
 * content://dev.cobalt.deeplinkplacebotarget.received. delete() clears it. The activities and this
 * provider run in the same process; a fresh process starts with an empty log.
 */
public class ReceivedIntentsProvider extends ContentProvider {
  static final String COLUMN_ACTIVITY = "activity";
  static final String COLUMN_ACTION = "action";
  static final String COLUMN_DATA = "data";
  static final String COLUMN_CATEGORIES = "categories";
  static final String COLUMN_FLAGS = "flags";
  static final String COLUMN_HAS_SELECTOR = "has_selector";
  static final String COLUMN_EXTRAS = "extras";
  static final String COLUMN_REFERRER = "referrer";
  static final String COLUMN_TYPE = "type";
  private static final String[] COLUMNS = {
    COLUMN_ACTIVITY,
    COLUMN_ACTION,
    COLUMN_DATA,
    COLUMN_CATEGORIES,
    COLUMN_FLAGS,
    COLUMN_HAS_SELECTOR,
    COLUMN_EXTRAS,
    COLUMN_REFERRER,
    COLUMN_TYPE
  };

  private static final List<ContentValues> sRows = new ArrayList<>();

  static void add(ContentValues row) {
    synchronized (sRows) {
      sRows.add(row);
    }
  }

  @Override
  public boolean onCreate() {
    return true;
  }

  @Override
  public Cursor query(
      Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
    MatrixCursor cursor = new MatrixCursor(COLUMNS);
    synchronized (sRows) {
      for (ContentValues row : sRows) {
        Object[] values = new Object[COLUMNS.length];
        for (int i = 0; i < COLUMNS.length; i++) {
          values[i] = row.get(COLUMNS[i]);
        }
        cursor.addRow(values);
      }
    }
    return cursor;
  }

  @Override
  public int delete(Uri uri, String selection, String[] selectionArgs) {
    synchronized (sRows) {
      int count = sRows.size();
      sRows.clear();
      return count;
    }
  }

  @Override
  public String getType(Uri uri) {
    return null;
  }

  @Override
  public Uri insert(Uri uri, ContentValues values) {
    throw new UnsupportedOperationException();
  }

  @Override
  public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
    throw new UnsupportedOperationException();
  }
}
