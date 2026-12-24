#include <gtest/gtest.h>

#include "LeftColumn.h"

TEST(LeftColumn, KeepsItsWidthWhereThereIsRoom) {
  const LeftColumn column{300.0f};
  EXPECT_FLOAT_EQ(column.shown(1280.0f), 300.0f);
  EXPECT_FLOAT_EQ(column.shown(900.0f), 300.0f);
}

TEST(LeftColumn, LeavesTheSchematicRoomInANarrowWindowAndComesBack) {
  const LeftColumn column{300.0f};
  EXPECT_FLOAT_EQ(column.shown(390.0f), 130.0f);
  EXPECT_FLOAT_EQ(column.shown(1280.0f), 300.0f);
}

TEST(LeftColumn, IsDraggedFromWhereItIsDrawn) {
  LeftColumn column{300.0f};
  column.drag(-30.0f, 390.0f, 290.0f);
  EXPECT_FLOAT_EQ(column.shown(390.0f), 100.0f);
  EXPECT_FLOAT_EQ(column.shown(1280.0f), 100.0f);
}

TEST(LeftColumn, CanBeDraggedPastItsShare) {
  LeftColumn column{300.0f};
  column.drag(70.0f, 400.0f, 300.0f);
  EXPECT_NEAR(column.shown(400.0f), 400.0f / 3.0f + 70.0f, 0.01f);
  column.drag(500.0f, 400.0f, 300.0f);
  EXPECT_FLOAT_EQ(column.shown(400.0f), 300.0f);
  EXPECT_FLOAT_EQ(column.shown(200.0f), 150.0f);  // the same share of a narrower one
}

TEST(LeftColumn, AStillMouseChangesNothing) {
  LeftColumn column{300.0f};
  column.drag(0.0f, 390.0f, 290.0f);
  EXPECT_FLOAT_EQ(column.width, 300.0f);
}
