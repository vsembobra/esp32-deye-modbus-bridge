#pragma once
#include "esphome/core/hal.h"

namespace esphome {
namespace captive_portal {
const char WIFI_ONLY_INDEX[] PROGMEM = R"HTML(<!doctype html>
<html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Подключение Wi-Fi</title>
<style>body{font:16px system-ui;background:#eef1f4;color:#192432;margin:0;padding:24px}
main{max-width:400px;margin:5vh auto;background:white;padding:28px;border-radius:14px}
h1{font-size:24px}label{display:block;margin:20px 0 6px}input,button{box-sizing:border-box;width:100%;padding:12px;font:inherit;border:1px solid #a5b0bd;border-radius:7px}
button{margin-top:24px;background:#174e77;color:white;border:0;cursor:pointer}p{line-height:1.5}</style>
<main><h1>Подключение Wi-Fi</h1><p id="status">Выберите сеть роутера или введите её название.</p>
<form action="/wifisave" method="post" id="setup">
<label for="ssid">Сеть Wi-Fi</label><input id="ssid" name="ssid" list="networks" maxlength="32" autocomplete="off" required><datalist id="networks"></datalist>
<label for="psk">Пароль Wi-Fi</label><input id="psk" name="psk" type="password" maxlength="64" autocomplete="off">
<button type="submit">Подключить</button></form></main>
<script>
if(new URLSearchParams(location.search).has('save')){
 document.getElementById('status').textContent='Настройки сохранены, подключаемся к Wi-Fi. При ошибке введите сеть и пароль заново.';
}
fetch('/config.json').then(r=>r.json()).then(data=>{
 for(const ap of data.aps||[])if(ap.ssid){const option=document.createElement('option');option.value=ap.ssid;document.getElementById('networks').appendChild(option);}
}).catch(()=>{document.getElementById('status').textContent='Введите название сети роутера и пароль.';});
</script></html>)HTML";
}  // namespace captive_portal
}  // namespace esphome
