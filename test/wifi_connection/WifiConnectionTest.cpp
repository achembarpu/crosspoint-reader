#include <gtest/gtest.h>

#include "WifiConnectionStatus.h"

TEST(WifiConnection, AllowsRadioToRecoverFromNoSsidDuringAttempt) {
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, 1000, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, 2000, 7000), WifiConnectionOutcome::Connected);
}

TEST(WifiConnection, ReportsNotFoundOnlyWhenTheConnectionDeadlineExpires) {
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, 7000, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, 7001, 7000), WifiConnectionOutcome::NetworkNotFound);
}

TEST(WifiConnection, ReportsAuthenticationFailureAndTimeout) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECT_FAILED, 1000, 7000), WifiConnectionOutcome::Failed);
  EXPECT_EQ(wifiConnectionOutcome(WL_IDLE_STATUS, 7001, 7000), WifiConnectionOutcome::TimedOut);
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, 7000, 7000), WifiConnectionOutcome::Pending);
}

TEST(WifiConnection, AcceptsSuccessAtOrAfterTheDeadline) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, 7001, 7000), WifiConnectionOutcome::Connected);
}

TEST(WifiConnection, SavedNetworkHasTimeToFinishAllChannelScan) {
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, 9000, WIFI_CONNECTION_TIMEOUT_MS), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, 12000, WIFI_CONNECTION_TIMEOUT_MS), WifiConnectionOutcome::Connected);
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, WIFI_CONNECTION_TIMEOUT_MS + 1, WIFI_CONNECTION_TIMEOUT_MS),
            WifiConnectionOutcome::TimedOut);
}
