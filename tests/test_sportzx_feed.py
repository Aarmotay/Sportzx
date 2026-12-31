import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from Sportzx import SportzxClient


class SportzxFeedTests(unittest.TestCase):
    def setUp(self):
        self.client = SportzxClient()

    def test_slash_formatted_feed_datetime_is_accepted(self):
        start = datetime.now(timezone.utc) + timedelta(days=1)
        event = {
            "cat": "Football",
            "eventInfo": {"startTime": start.strftime("%Y/%m/%d %H:%M:%S %z")},
        }

        self.assertTrue(self.client._is_current_or_upcoming(event))

    def test_published_feed_uses_hls_links_without_api_keys(self):
        start = datetime.now(timezone.utc) + timedelta(days=1)
        event = {
            "id": 123,
            "title": "Match",
            "cat": "Football",
            "eventInfo": {
                "eventName": "Home vs Away",
                "startTime": start.strftime("%Y/%m/%d %H:%M:%S %z"),
            },
            "decoded_channels": [
                {
                    "title": "HLS",
                    "link": (
                        "https://streams.example/live.m3u8?token=test"
                        "|Referer=https%3A%2F%2Fexample.com&User-Agent=feed-test"
                    ),
                    "api": "key-id:key-value",
                },
                {
                    "title": "DASH",
                    "link": "https://streams.example/live.mpd",
                    "api": "key-id:key-value",
                },
            ],
        }

        channels = self.client._channels_from_published_feed([event])

        self.assertEqual(len(channels), 1)
        self.assertEqual(
            channels[0].stream_url,
            "https://streams.example/live.m3u8?token=test",
        )
        self.assertEqual(
            channels[0].headers,
            "Referer=https%3A%2F%2Fexample.com&User-Agent=feed-test",
        )
        self.assertIsNone(channels[0].api)
        self.assertIsNone(channels[0].keyid)
        self.assertIsNone(channels[0].key)

    def test_playlist_preserves_published_hls_options(self):
        start = datetime.now(timezone.utc) + timedelta(days=1)
        channel = self.client._channels_from_published_feed([
            {
                "id": 123,
                "title": "Match",
                "cat": "Football",
                "eventInfo": {
                    "eventName": "Home vs Away",
                    "startTime": start.strftime("%Y/%m/%d %H:%M:%S %z"),
                },
                "decoded_channels": [
                    {
                        "title": "HLS",
                        "link": (
                            "https://streams.example/live.m3u8"
                            "|Referer=https%3A%2F%2Fexample.com&User-Agent=feed-test"
                        ),
                    }
                ],
            }
        ])

        with TemporaryDirectory() as output_dir:
            path = Path(output_dir) / "playlist.m3u8"
            playlist = self.client.generate_m3u(channel, filename=str(path))

        self.assertIn(
            "https://streams.example/live.m3u8"
            "|Referer=https%3A%2F%2Fexample.com&User-Agent=feed-test",
            playlist,
        )

    def test_primary_api_failure_uses_published_feed(self):
        expected = []
        with (
            patch.object(self.client, "_get_api_url", return_value=None),
            patch.object(self.client, "_fetch_published_feed", return_value=expected) as fetch,
        ):
            self.assertEqual(self.client.get_channels(), expected)

        fetch.assert_called_once_with()


if __name__ == "__main__":
    unittest.main()
