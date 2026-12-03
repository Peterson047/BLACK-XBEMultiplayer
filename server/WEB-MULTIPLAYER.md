# Ponte para clientes do navegador

O cliente web usa o protocolo nativo 0.4.1 (versão de rede 3) sobre
WebSocket binário. A ponte `web_bridge.py` mantém um socket UDP conectado
por navegador e encaminha os datagramas ao servidor nativo existente.
Não recebe ISO, XBE, recursos do jogo ou caminhos escolhidos pelo cliente.

## Instalação na mesma VPS do servidor UDP

```sh
sudo apt-get install python3-venv
sudo install -d -m 755 /opt/black-web-bridge
sudo install -m 644 server/web_bridge.py server/requirements-web.txt /opt/black-web-bridge/
sudo python3 -m venv /opt/black-web-bridge/venv
sudo /opt/black-web-bridge/venv/bin/pip install -r /opt/black-web-bridge/requirements-web.txt
sudo install -m 644 server/black-web-bridge.service /etc/systemd/system/
printf '%s\n' 'BLACK_WEB_ORIGIN=https://example.com' | sudo tee /etc/black-web-bridge.env
sudo systemctl daemon-reload
sudo systemctl enable --now black-web-bridge
```

A unidade usa usuário dinâmico sem privilégios, escuta apenas em
`127.0.0.1:8765` e encaminha para `127.0.0.1:1508`. O servidor nativo
continua em sua própria unidade. As origens locais `http://localhost:8103`
e `http://localhost:8080` também são aceitas para validação; remova esses argumentos na unidade se não
for mais necessário. Origens precisam corresponder exatamente, sem barra final.

## HTTPS e WebSocket público

A página do jogo precisa de HTTPS e dos cabeçalhos COOP/COEP para usar
WebGPU e memória compartilhada. Uma página HTTPS deve acessar a ponte por
`wss://`. Se o site estiver na Vercel, use um subdomínio próprio apontando
para a VPS; não é necessário mover o site.

Configure DNS e um certificado válido para o subdomínio. No proxy HTTPS,
encaminhe somente `/black` para `http://127.0.0.1:8765` com HTTP/1.1 e
os cabeçalhos `Upgrade` e `Connection`. Exemplo de localização Nginx:

```nginx
location = /black {
    proxy_pass http://127.0.0.1:8765;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_set_header Host $host;
    proxy_read_timeout 75s;
    proxy_send_timeout 75s;
    proxy_buffering off;
}
```

No formulário online do jogo, informe `wss://SEU-SUBDOMINIO/black`.
O gateway tem upstream fixo; seu endereço não é um proxy UDP genérico.

## Validação e diagnóstico

É possível testar sem publicar a ponte, usando túnel SSH:

```sh
ssh -N -L 127.0.0.1:8767:127.0.0.1:8765 USUARIO@VPS
python3 tests/test_web_bridge.py ws://localhost:8767/black
```

O teste usa origem `http://localhost:8103`, entra com dois clientes
temporários no servidor real, verifica IDs distintos, chat e desconexão,
e verifica rejeição de origem e pacote inválidos. Não comprova uma partida
renderizada. Esse segundo teste é feito com `tests/probe_browser_iso.mjs`,
`BLACK_PROBE_BRIDGE=ws://localhost:8767/black` e `BLACK_PROBE_PEER=1`.

```sh
sudo systemctl status black-web-bridge
sudo journalctl -u black-web-bridge --since '10 minutes ago'
sudo systemctl stop black-web-bridge
```

Uma conexão WebSocket aberta ainda não é admissão no jogo. O cliente só
mostra conectado depois do `JoinAck` nativo. O TDM exige jogadores nos
dois times e equipamento confirmado antes de iniciar a partida.
