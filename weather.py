import os
from pathlib import Path

import requests

URL = "https://rt.ambientweather.net/v1/devices"


def load_env(path):
    if not path.is_file():
        return
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        os.environ.setdefault(key.strip(), value.strip().strip("'\""))


load_env(Path(__file__).resolve().parent / ".env")


def fetch_pws_metric():
    params = {
        "applicationKey": os.environ["WEATHER_APP_KEY"],
        "apiKey": os.environ["WEATHER_STATION_KEY"],
    }
    data = requests.get(URL, params=params, timeout=10).json()[0]
    d = data["lastData"]
    f_to_c = lambda f: round((f - 32) * 5 / 9, 1)
    mph_to_kmh = lambda m: round(m * 1.60934, 1)
    inhg_to_kpa = lambda p: round(p * 3.38639, 2)
    in_to_mm = lambda r: round(r * 25.4, 1)

    return {
        "station": data["info"]["name"],
        "updated_utc": d["date"],
        "temp_c": f_to_c(d["tempf"]),
        "feels_like_c": f_to_c(d["feelsLike"]),
        "dew_point_c": f_to_c(d["dewPoint"]),
        "humidity_pct": d["humidity"],
        "wind_kmh": mph_to_kmh(d["windspeedmph"]),
        "gust_kmh": mph_to_kmh(d["windgustmph"]),
        "wind_dir_deg": d["winddir"],
        "pressure_kpa": inhg_to_kpa(d["baromrelin"]),
        "rain_daily_mm": in_to_mm(d["dailyrainin"]),
    }
