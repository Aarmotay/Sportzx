    def _clean_category(self, category: str) -> str:
        cleaned = self.EMOJI_RE.sub("", str(category or "")).strip()
        cleaned = re.sub(r"\s+", " ", cleaned)
        if not cleaned:
            return "Sportzx"
        if cleaned.islower():
            cleaned = cleaned[:1].upper() + cleaned[1:]
        return cleaned

    def _local_time_label(self, event_time: str) -> str:
        start = self._parse_event_datetime(event_time)
        if start is None:
            return ""
        try:
            from zoneinfo import ZoneInfo
            tz = ZoneInfo(self.timezone_name)
        except Exception:
            tz = timezone(timedelta(hours=1))
        return start.astimezone(tz).strftime("%H:%M")

    @staticmethod
    def _stream_request_headers(ch: SportzxChannel) -> dict:
        headers = {}
        option_text = ch.headers or ""
        if not option_text and "|" in ch.stream_url:
            option_text = ch.stream_url.split("|", 1)[1]
        for option in option_text.lstrip("|").split("&"):
            key_name, sep, value = option.partition("=")
            key_name = key_name.strip()
            value = value.strip()
            if sep and key_name and value:
                headers[key_name] = value
        if ch.referer and not any(
            key.lower() in ("referer", "referrer") for key in headers
        ):
            headers["Referer"] = ch.referer
        if ch.origin and not any(key.lower() == "origin" for key in headers):
            headers["Origin"] = ch.origin
        return headers

    @staticmethod
    def _read_prefix(response, size: int = 4096) -> bytes:
        raw = getattr(response, "raw", None)
        if raw is not None and hasattr(raw, "read"):
            try:
                return raw.read(size, decode_content=True) or b""
            except TypeError:
                return raw.read(size) or b""
        return (getattr(response, "content", b"") or b"")[:size]

    @staticmethod
    def _close_response(response) -> None:
        close = getattr(response, "close", None)
        if callable(close):
            try:
                close()
            except Exception:
                pass

    @staticmethod
    def _vlc_header_lines(headers: str) -> List[str]:
        referer = ""
        user_agent = ""
        for option in (headers or "").lstrip("|").split("&"):
            key_name, sep, value = option.partition("=")
            key_name = key_name.strip().lower()
            value = value.strip()
            if not sep or not key_name or not value:
                continue
            if key_name in ("referer", "referrer") and not referer:
                referer = value
            elif key_name in ("user-agent", "user_agent") and not user_agent:
                user_agent = value
        result = []
        if referer:
            result.append(f"#EXTVLCOPT:http-referrer={referer}")
        if user_agent:
            result.append(f"#EXTVLCOPT:http-user-agent={user_agent}")
        return result

    @staticmethod
    def _is_placeholder_image(body: bytes, content_type: str = "") -> bool:
        if content_type and content_type.lower().strip().startswith("image/"):
            return True
        data = (body or b"").lstrip()
        if data.startswith((b"\x89PNG\r\n\x1a\n", b"\xff\xd8\xff", b"GIF87a", b"GIF89a")):
            return True
        if len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WEBP":
            return True
        return False

    def _stream_is_usable(self, ch: SportzxChannel) -> bool:
        """Drop links that return 403/404 or serve an image instead of video."""
        url = ch.stream_url.split("|", 1)[0].strip()
        headers = self._stream_request_headers(ch)
        try:
            resp = self.session.get(
                url,
                headers=headers,
                timeout=self.timeout,
                stream=True,
                allow_redirects=True,
            )
        except Exception as e:
            print(f"Stream check skipped {url}: {e}")
            return True

        try:
            status = resp.status_code
            if status in (403, 404):
                print(f"Drop stream ({status}): {url}")
                return False
            if status != 200:
                return True

            if url.lower().split("?", 1)[0].endswith(".mpd"):
                body = self._read_prefix(resp, 2048)
                if self._is_placeholder_image(
                    body, resp.headers.get("Content-Type", "")
                ):
                    print(f"Drop stream (placeholder image): {url}")
                    return False
                return True

            body = self._read_prefix(resp, 65536)
            text = body.decode("utf-8", errors="ignore").lstrip("\ufeff \t\r\n")
            if not text.startswith("#EXTM3U"):
                return True
            media_url = getattr(resp, "url", None) or url

            if "#EXT-X-STREAM-INF" in text:
                lines = [line.strip() for line in text.splitlines()]
                variants = []
                for index, line in enumerate(lines):
                    if line.startswith("#EXT-X-STREAM-INF"):
                        for candidate in lines[index + 1:]:
                            if candidate and not candidate.startswith("#"):
                                variants.append(urljoin(media_url, candidate))
                                break
                if not variants:
                    return True
                saw_blocked = ""
                for variant_url in variants:
                    result = self._check_hls_variant(url, variant_url, headers)
                    if result is True:
                        return True
                    if result == "image":
                        print(f"Drop stream (placeholder image): {url}")
                        return False
                    if isinstance(result, str) and result.startswith("blocked:"):
                        saw_blocked = result.split(":", 1)[1]
                if saw_blocked:
                    print(f"Drop stream ({saw_blocked}): {url}")
                    return False
                return True

            result = self._check_hls_media(url, media_url, text, headers)
            if result == "image":
                print(f"Drop stream (placeholder image): {url}")
                return False
            if isinstance(result, str) and result.startswith("blocked:"):
                print(f"Drop stream ({result.split(':', 1)[1]}): {url}")
                return False
            return True
        except Exception as e:
            print(f"Stream check skipped {url}: {e}")
            return True
        finally:
            self._close_response(resp)

    def _check_hls_media(self, url, media_url, text, headers):
        segment = None
        for line in text.splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                segment = line
                break
        if not segment:
            return None

        segment_url = urljoin(media_url, segment)
        segment_headers = dict(headers)
        segment_headers["Range"] = "bytes=0-2047"
        try:
            sresp = self.session.get(
                segment_url,
                headers=segment_headers,
                timeout=self.timeout,
                stream=True,
                allow_redirects=True,
            )
        except Exception:
            return None
        try:
            if sresp.status_code in (403, 404):
                return f"blocked:{sresp.status_code}"
            if sresp.status_code not in (200, 206):
                return None
            prefix = self._read_prefix(sresp, 2048)
            if self._is_placeholder_image(
                prefix, sresp.headers.get("Content-Type", "")
            ):
                return "image"
            return True
        finally:
            self._close_response(sresp)

    def _check_hls_variant(self, url, variant_url, headers):
        try:
            vresp = self.session.get(
                variant_url,
                headers=headers,
                timeout=self.timeout,
                stream=True,
                allow_redirects=True,
            )
        except Exception:
            return None
        try:
            if vresp.status_code in (403, 404):
                return f"blocked:{vresp.status_code}"
            if vresp.status_code != 200:
                return None
            vbody = self._read_prefix(vresp, 65536)
            text = vbody.decode("utf-8", errors="ignore").lstrip("\ufeff \t\r\n")
            if not text.startswith("#EXTM3U"):
                return None
            media_url = getattr(vresp, "url", None) or variant_url
            return self._check_hls_media(url, media_url, text, headers)
        finally:
            self._close_response(vresp)

    def _write_epg(self, entries, filename: str, generic_logo: str) -> None:
        root = ET.Element("tv", {"generator-info-name": "sportzx"})
        seen_channels = set()
        for tvg_id, display_name, group, ch in entries:
            if tvg_id not in seen_channels:
                seen_channels.add(tvg_id)
                channel_el = ET.SubElement(root, "channel", {"id": tvg_id})
                display_el = ET.SubElement(channel_el, "display-name", {"lang": "en"})
                display_el.text = display_name
                if generic_logo:
                    ET.SubElement(channel_el, "icon", {"src": generic_logo})
            start = self._parse_event_datetime(ch.event_time)
            if start is None:
                continue
            stop = self._parse_event_datetime(ch.end_time)
            if stop is None or stop <= start:
                stop = start + timedelta(hours=2)
            programme_el = ET.SubElement(
                root,
                "programme",
                {
                    "start": start.strftime("%Y%m%d%H%M%S +0000"),
                    "stop": stop.strftime("%Y%m%d%H%M%S +0000"),
                    "channel": tvg_id,
                },
            )
            title_el = ET.SubElement(programme_el, "title", {"lang": "en"})
            title_el.text = ch.event_title or "Sport"
            if group:
                category_el = ET.SubElement(programme_el, "category", {"lang": "en"})
                category_el.text = group
        ET.indent(root)
        xml_bytes = ET.tostring(root, encoding="utf-8", xml_declaration=True)
        try:
            with open(filename, "wb") as f:
                f.write(xml_bytes + b"\n")
            print(f"EPG creato: {filename}")
        except Exception as e:
            print(f"Errore salvataggio EPG: {e}")

    def generate_m3u(self,
                     channels: List[SportzxChannel],
                     filename: str = "Sportzx.m3u8",
                     generic_logo: str = "https://via.placeholder.com/512/000000/FFFFFF?text=Sport",
                     epg_filename: Optional[str] = "epg.xml") -> str:
        header = f'#EXTM3U url-tvg="{self.epg_url}"' if self.epg_url else "#EXTM3U"
        lines = [header, "#EXT-X-VERSION:3", ""]

        candidates = []
        seen_streams = set()

        for ch in channels:
            raw_stream_url = (ch.stream_url or "").strip()
            embedded_headers = ""
            if "|" in raw_stream_url:
                raw_stream_url, embedded_headers = raw_stream_url.split("|", 1)
            stream_url_lower = raw_stream_url.lower()
            stream_path = stream_url_lower.split("?", 1)[0]
            if not raw_stream_url or not (
                stream_path.endswith((".mpd", ".m3u8"))
                or ".m3u8" in stream_url_lower
            ):
                continue

            headers = (ch.headers or embedded_headers or "").strip().lstrip("|")
            stream_key = (raw_stream_url, headers, ch.keyid or "", ch.key or "")
            if stream_key in seen_streams:
                continue

            seen_streams.add(stream_key)
            candidates.append((ch, headers))

        if self.verify_streams and candidates:
            from concurrent.futures import ThreadPoolExecutor

            with ThreadPoolExecutor(max_workers=self.STREAM_CHECK_WORKERS) as pool:
                usable = list(
                    pool.map(lambda item: self._stream_is_usable(item[0]), candidates)
                )
            dropped = sum(1 for ok in usable if not ok)
            if dropped:
                print(f"Stream check: removed {dropped} dead or blocked links")
            candidates = [
                item for item, ok in zip(candidates, usable) if ok
            ]

        included = 0
        seen_tvg_ids = set()
        epg_entries = []

        for ch, headers in candidates:
            included += 1

            # Nome evento
            evento = (ch.event_title or "Evento").strip()

            # Orario locale nell'evento (gestisce l'ora legale)
            orario = self._local_time_label(ch.event_time)
            orario_part = f" {orario}" if orario else ""

            # Canale tra parentesi se diverso
            canale = ""
            if ch.channel_title and ch.channel_title.strip():
                tit_canale = ch.channel_title.strip()
                if tit_canale.lower() not in evento.lower():
                    canale = f" ({tit_canale})"

            nome_finale = f"{evento}{orario_part}{canale}".strip()

            # Pulizia
            nome_pulito = re.sub(r'[^\w\s\-\:\(\)\,\.\']', ' ', nome_finale).strip()

            gruppo = self._clean_category(ch.event_cat)

            tvg = re.sub(r'[^a-z0-9]', '', nome_pulito.lower())
            if tvg:
                base_tvg_id = tvg[:50]
            elif ch.event_id:
                base_tvg_id = f"sportzx-{ch.event_id[:8]}"
            else:
                digest = hashlib.sha1(ch.stream_url.encode("utf-8")).hexdigest()
                base_tvg_id = f"sportzx-{digest[:8]}"

            tvg_id = base_tvg_id
            suffix = 2
            while tvg_id in seen_tvg_ids:
                tvg_id = f"{base_tvg_id[:47]}-{suffix}"
                suffix += 1
            seen_tvg_ids.add(tvg_id)

            extinf = (
                f'#EXTINF:-1 tvg-id="{tvg_id}" '
                f'tvg-logo="{generic_logo}" '
                f'group-title="{gruppo}",{nome_pulito}'
            )

            lines.append(extinf)
            if ch.keyid and ch.key:
                lines.append("#KODIPROP:inputstream.adaptive.license_type=clearkey")
                lines.append(f"#KODIPROP:inputstream.adaptive.license_key={ch.keyid}:{ch.key}")

            is_hls = (
                ch.stream_url.lower().split("?", 1)[0].endswith(".m3u8")
                or ".m3u8" in ch.stream_url.lower().split("|", 1)[0]
            )
            if headers and is_hls:
                lines.extend(self._vlc_header_lines(headers))

            stream_url = ch.stream_url.split("|", 1)[0].strip()
            if headers:
                stream_url += f"|{headers}"
            lines.append(stream_url)
            lines.append("")
            epg_entries.append((tvg_id, nome_pulito, gruppo, ch))

        contenuto = "\n".join(lines).rstrip()

        try:
            with open(filename, "w", encoding="utf-8") as f:
                f.write(contenuto + "\n")
            print(f"Playlist creata: {filename}")
            print(f"Canali inseriti: {included}")
        except Exception as e:
            print(f"Errore salvataggio: {e}")

        if epg_filename:
            epg_path = epg_filename
            if not os.path.isabs(epg_path):
                epg_path = os.path.join(os.path.dirname(filename) or ".", epg_path)
            self._write_epg(epg_entries, epg_path, generic_logo)

        return contenuto


# ────────────────────────────────────────────────
if __name__ == "__main__":
    excluded_env = os.getenv("SPORTZX_EXCLUDED_CATEGORIES", "")
    excluded_categories = ["adult", "test", "xxx"]
    if excluded_env:
        try:
            parsed = json.loads(excluded_env)
            if isinstance(parsed, list):
                excluded_categories = [str(x).strip() for x in parsed if str(x).strip()]
            else:
                excluded_categories = [x.strip() for x in str(excluded_env).split(",") if x.strip()]
        except Exception:
            excluded_categories = [x.strip() for x in str(excluded_env).split(",") if x.strip()]

    timeout_env = os.getenv("SPORTZX_TIMEOUT", "15")
    try:
        timeout_val = int(timeout_env)
    except Exception:
        timeout_val = 15

    output_file = os.getenv("SPORTZX_OUTPUT", "Sportzx.m3u8")
    logo_url = os.getenv("SPORTZX_LOGO", "https://i.postimg.cc/d3Bxy9ss/sportzx-football-live-tv-hd-logo-removebg-preview.png")

    epg_file = os.getenv("SPORTZX_EPG", "epg.xml")

    client = SportzxClient(
        excluded_categories=excluded_categories,
        timeout=timeout_val
    )

    print("Recupero canali...")
    canali = client.get_channels()

    print(f"Trovati {len(canali)} canali in totale")

    if canali:
        print(f"Creo playlist {output_file} ...")
        client.generate_m3u(
            channels=canali,
            filename=output_file,
            generic_logo=logo_url,
            epg_filename=epg_file
        )
    else:
        print("Nessun canale trovato")
