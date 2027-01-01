    def _fetch_and_decrypt(self, url: str):
        try:
            r = self.session.get(url, timeout=self.timeout)
            r.raise_for_status()
            doc = r.json()
            if isinstance(doc, dict):
                encrypted = doc.get("data") or ""
            elif isinstance(doc, str):
                encrypted = doc
            else:
                encrypted = ""
            if not isinstance(encrypted, str) or not encrypted.strip():
                return {}
            decrypted = self._decrypt_data(encrypted)
            if not decrypted:
                return {}
            return json.loads(decrypted)
        except Exception as e:
            print(f"Fetch/decrypt failed {url}: {e}")
            return {}

    def _get_api_url(self) -> Optional[str]:
        install_url = "https://firebaseinstallations.googleapis.com/v1/projects/sportzx-7cc3f/installations"
        install_headers = {
            "Accept": "application/json",
            "Content-Type": "application/json",
            "User-Agent": "Dalvik/2.1.0 (Linux; Android 13)",
            "X-Android-Cert": "A0047CD121AE5F71048D41854702C52814E2AE2B",
            "X-Android-Package": "com.sportzx.live",
            "x-firebase-client": "H4sIAAAAAAAAAKtWykhNLCpJSk0sKVayio7VUSpLLSrOzM9TslIyUqoFAFyivEQfAAAA",
            "x-goog-api-key": "AIzaSyBa5qiq95T97xe4uSYlKo0Wosmye_UEf6w",
        }
        install_body = {
            "fid": "eOaLWBo8S7S1oN-vb23mkf",
            "appId": "1:446339309956:android:b26582b5d2ad841861bdd1",
            "authVersion": "FIS_v2",
            "sdkVersion": "a:18.0.0"
        }

        try:
            r = self.session.post(
                install_url,
                json=install_body,
                headers=install_headers,
                timeout=self.timeout
            )

            print(f"Firebase Install HTTP status: {r.status_code}")

            r.raise_for_status()

            auth_token = r.json()["authToken"]["token"]

        except Exception as e:
            print(f"Firebase Install error: {e}")
            return None

        config_url = "https://firebaseremoteconfig.googleapis.com/v1/projects/446339309956/namespaces/firebase:fetch"
        config_headers = {
            "Content-Type": "application/json",
            "User-Agent": "Dalvik/2.1.0 (Linux; Android 13)",
            "X-Android-Cert": "A0047CD121AE5F71048D41854702C52814E2AE2B",
            "X-Android-Package": "com.sportzx.live",
            "X-Firebase-RC-Fetch-Type": "BASE/1",
            "X-Goog-Api-Key": "AIzaSyBa5qiq95T97xe4uSYlKo0Wosmye_UEf6w",
            "X-Goog-Firebase-Installations-Auth": auth_token,
        }

        config_body = {
            "appVersion": "2.5",
            "firstOpenTime": "2025-11-10T16:00:00.000Z",
            "timeZone": "Europe/Rome",
            "appInstanceIdToken": auth_token,
            "languageCode": "it-IT",
            "appBuild": "12",
            "appInstanceId": "eOaLWBo8S7S1oN-vb23mkf",
            "countryCode": "IT",
            "appId": "1:446339309956:android:b26582b5d2ad841861bdd1",
            "platformVersion": "33",
            "sdkVersion": "22.1.2",
            "packageName": "com.sportzx.live"
        }

        try:
            r = self.session.post(config_url, json=config_body, headers=config_headers, timeout=self.timeout)
            r.raise_for_status()
            api_url = r.json().get("entries", {}).get("api_url")
            return api_url.strip() if isinstance(api_url, str) and api_url.strip() else None
        except Exception as e:
            print(f"Remote Config error: {e}")
            return None

    def _channel_from_data(
        self,
        event: dict,
        channel: dict,
        *,
        allow_api_keys: bool = True,
        require_hls: bool = False,
    ) -> Optional[SportzxChannel]:
        link = channel.get("link", "")
        if not isinstance(link, str) or not link.strip():
            return None

        parts = link.split("|", 1)
        stream_url = parts[0].strip()
        if require_hls and not stream_url.lower().split("?", 1)[0].endswith(".m3u8"):
            return None

        referer = None
        origin = None
        headers = parts[1].strip() if len(parts) > 1 else None
        if len(parts) > 1:
            for option in parts[1].split("&"):
                key_name, _, value = option.partition("=")
                key_name = key_name.strip().lower()
                value = value.strip()
                if key_name in ("referer", "referrer"):
                    referer = value
                elif key_name == "origin":
                    origin = value

        api_val = channel.get("api") if allow_api_keys else None
        keyid = key = None
        if isinstance(api_val, str) and ":" in api_val:
            keyid, key = api_val.split(":", 1)

        info = event.get("eventInfo")
        if not isinstance(info, dict):
            info = {}
        start_raw = info.get("startTime") or event.get("startTime") or ""
        start_time = "" if isinstance(start_raw, bool) else str(start_raw).strip()
        end_raw = info.get("endTime") or event.get("endTime") or ""
        end_time = "" if isinstance(end_raw, bool) else str(end_raw).strip()

        return SportzxChannel(
            event_title=str(event.get("title") or "Evento senza titolo"),
            event_id=str(event.get("id") or ""),
            event_cat=str(event.get("cat") or ""),
            event_name=str(info.get("eventName") or ""),
            event_time=start_time,
            channel_title=channel.get("title"),
            stream_url=stream_url,
            keyid=keyid,
            key=key,
            api=api_val,
            headers=headers,
            referer=referer,
            origin=origin,
            end_time=end_time,
        )

    def _channels_from_published_feed(self, events) -> List[SportzxChannel]:
        if not isinstance(events, list):
            return []

        channels_list: List[SportzxChannel] = []
        for event in events:
            if not isinstance(event, dict):
                continue
            category = str(event.get("cat") or "").strip()
            if (
                not category
                or self._clean_category(category).lower() in self.excluded_categories
                or not self._is_current_or_upcoming(event)
            ):
                continue

            decoded_channels = event.get("decoded_channels")
            if not isinstance(decoded_channels, list):
                continue

            for channel in decoded_channels:
                if not isinstance(channel, dict):
                    continue
                parsed = self._channel_from_data(
                    event,
                    channel,
                    allow_api_keys=False,
                    require_hls=True,
                )
                if parsed:
                    channels_list.append(parsed)

        return channels_list

    def _fetch_published_feed(self) -> List[SportzxChannel]:
        try:
            response = self.session.get(self.dudetv_feed_url, timeout=self.timeout)
            response.raise_for_status()
            channels = self._channels_from_published_feed(response.json())
            print(f"Published DUDE TV feed: {len(channels)} HLS channels")
            return channels
        except Exception as e:
            print(f"Published DUDE TV feed failed: {e}")
            return []

    def _fetch_channels_from_base(self, base_url: str) -> List[SportzxChannel]:
        base_url = base_url.rstrip("/")
        events = self._fetch_and_decrypt(f"{base_url}/events.json")
        if not isinstance(events, list):
            return []

        valid_events = [
            event
            for event in events
            if (
                isinstance(event, dict)
                and str(event.get("cat") or "").strip()
                and self._clean_category(event.get("cat")).lower()
                not in self.excluded_categories
                and self._is_current_or_upcoming(event)
            )
        ]

        channels_list: List[SportzxChannel] = []
        for event in valid_events:
            event_id = event.get("id")
            if not event_id:
                continue

            channels = None
            for suffix in ("", "e"):
                doc = self._fetch_and_decrypt(
                    f"{base_url}/channels/{event_id}{suffix}.json"
                )
                if isinstance(doc, list):
                    channels = doc
                    break
            if not channels:
                continue

            for channel in channels:
                if not isinstance(channel, dict):
                    continue
                parsed = self._channel_from_data(event, channel)
                if parsed:
                    channels_list.append(parsed)

        return channels_list

    def get_channels(self) -> List[SportzxChannel]:
        bases: List[str] = []
        api_url = self._get_api_url()
        if api_url:
            bases.append(api_url)
        for gateway in self.gateways:
            if gateway not in bases:
                bases.append(gateway)

        for base in bases:
            for attempt in range(self.GATEWAY_RETRIES + 1):
                channels_list = self._fetch_channels_from_base(base)
                if channels_list:
                    print(f"SportzX API: {len(channels_list)} channels from {base}")
                    return channels_list
                if attempt < self.GATEWAY_RETRIES:
                    print(f"No channels from {base}; retrying once")

        print("Primary SportzX API unavailable; trying the published DUDE TV feed")
        return self._fetch_published_feed()

