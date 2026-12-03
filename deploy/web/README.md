# Deploy da versão web (Docker)

Uma origem só: `https://<host>/` serve a página, `/disc/Black.iso` entrega os
blocos da ISO e `/black` é a ponte WebSocket → UDP para o servidor nativo 0.4.1.

```
navegador ──TLS──▶ nginx do host (certificado) ──▶ 127.0.0.1:8088 ┐
                                                                  ▼
                      [edge] web (nginx, só leitura) ──[front, interna]──▶ bridge ──[egress]──▶ UDP :1508 (black-server no host)
```

## O que está protegido
- A ISO **não entra na imagem**: é um volume somente leitura. O acesso padrão é
  `private` (só os IPs em `BLACK_DISC_ALLOW`). `public` libera para qualquer
  visitante; `off` obriga cada jogador a escolher a própria ISO.
- Só é servido `HEAD` ou `GET` com uma única faixa fechada (`bytes=N-M`). Sem
  Range, com várias faixas, aberto ou malformado → 416. Há limite de taxa por IP.
- Containers com sistema de arquivos só leitura, `cap_drop: ALL`,
  `no-new-privileges`, usuário sem privilégio, limites de memória e processos.
- A ponte não tem porta publicada: só o nginx a alcança pela rede interna
  `front`. O destino UDP é fixo, e a ponte aceita somente `BLACK_PUBLIC_ORIGIN`.
- Cabeçalhos: COOP/COEP/CORP (obrigatórios para WebGPU + SharedArrayBuffer),
  CSP `connect-src 'self'`, `frame-ancestors 'none'`, `nosniff`, sem referrer.
- O `.wasm` (35 MB) vai com gzip pré-comprimido (~4,8 MB) e é revalidado por
  ETag (304), sem baixar de novo a cada visita.

## Gerar e subir

```sh
# 1. runtime (no Ubuntu de desenvolvimento)
python3 deploy/web/package.py out/wasm64-release3      # gera out/web-dist
# 2. configuração
cp deploy/web/.env.example deploy/web/.env              # edite origem, ISO, acesso
# 3. imagens + containers
docker compose -f deploy/web/compose.yaml up -d --build
```

Na VPS, use `deploy/web/host-nginx.conf` como bloco HTTPS do subdomínio. Ele
substitui as antigas locations `/black` e `/disc`. Depois desative a unidade
systemd antiga, porque a ponte agora roda no container:

```sh
sudo systemctl disable --now black-web-bridge
sudo nginx -t && sudo systemctl reload nginx
```

O servidor nativo precisa escutar em todas as interfaces (como já está, porta
pública 1508), para a ponte alcançá-lo por `host.docker.internal`.
Esse nome aponta para o gateway da rede `egress` (172.31.250.1), não para o
`docker0`. O servidor responde a partir do gateway, e a ponte descarta respostas
que venham de outro endereço.

## Para enviar à VPS
Só são necessários `deploy/web/`, `server/web_bridge.py` e `out/web-dist/`.
Por exemplo:

```sh
rsync -a --relative deploy/web server/web_bridge.py out/web-dist USUARIO@VPS:/opt/black-web/
ssh USUARIO@VPS 'cd /opt/black-web && docker compose -f deploy/web/compose.yaml up -d --build'
```

## Teste local
Com `.env` apontando a ISO local, `BLACK_PUBLIC_ORIGIN=http://localhost:8088`,
`BLACK_DISC_ALLOW=172.16.0.0/12` e `BLACK_UDP_UPSTREAM=<IP do servidor>`, abra
`http://localhost:8088` (localhost conta como contexto seguro para WebGPU).
