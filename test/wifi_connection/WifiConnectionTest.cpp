#include <gtest/gtest.h>

#include "WifiConnectionStatus.h"

TEST(WifiConnection, AllowsRadioToRecoverFromNoSsidDuringAttempt) {
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, false, 1000, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, true, 2000, 7000), WifiConnectionOutcome::Connected);
}

TEST(WifiConnection, ReportsNotFoundOnlyWhenTheConnectionDeadlineExpires) {
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, false, 7000, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_NO_SSID_AVAIL, false, 7001, 7000), WifiConnectionOutcome::NetworkNotFound);
}

TEST(WifiConnection, ReportsAuthenticationFailureAndTimeout) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECT_FAILED, false, 1000, 7000), WifiConnectionOutcome::Failed);
  EXPECT_EQ(wifiConnectionOutcome(WL_IDLE_STATUS, false, 7001, 7000), WifiConnectionOutcome::TimedOut);
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, false, 7000, 7000), WifiConnectionOutcome::Pending);
}

TEST(WifiConnection, AcceptsSuccessAtOrAfterTheDeadline) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, true, 7001, 7000), WifiConnectionOutcome::Connected);
}

TEST(WifiConnection, SavedNetworkHasTimeToFinishAllChannelScan) {
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, false, 9000, WIFI_CONNECTION_TIMEOUT_MS),
            WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, true, 12000, WIFI_CONNECTION_TIMEOUT_MS),
            WifiConnectionOutcome::Connected);
  EXPECT_EQ(wifiConnectionOutcome(WL_DISCONNECTED, false, WIFI_CONNECTION_TIMEOUT_MS + 1, WIFI_CONNECTION_TIMEOUT_MS),
            WifiConnectionOutcome::TimedOut);
}

TEST(WifiConnection, WaitsForTheRequestedNetworkToHaveAnAddress) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, false, 1000, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, false, 7001, 7000), WifiConnectionOutcome::TimedOut);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, true, 1500, 7000), WifiConnectionOutcome::Connected);
}

TEST(WifiConnection, AllowsTheDriverToReplaceStaleFailureStatus) {
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECT_FAILED, false, 50, 7000), WifiConnectionOutcome::Pending);
  EXPECT_EQ(wifiConnectionOutcome(WL_CONNECTED, true, 100, 7000), WifiConnectionOutcome::Connected);
}
