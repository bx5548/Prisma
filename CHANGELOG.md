# Histórico de versões

## 0.9.16 · 2 de janeiro de 2027

- O Prisma lista vídeos de pastas HTTPS compatíveis e identifica episódios pela temporada e pelo número no nome do arquivo.
- Ajustes na sincronização de áudio e vídeo com TrueHD via HDMI. Se a transmissão for interrompida, o player avisa sobre a conexão e a saída exclusiva sem trocar automaticamente para PCM.

## 0.9.15 · 30 de dezembro de 2026

### Reprodução e HDR

- Em telas que anunciam HDR10 sem Dolby Vision, o modo Priorizar Dolby Vision solicita a base HDR10 para vídeos HEVC compatíveis dos perfis 7 e 8.1. O perfil 5 continua sem conversão para HDR10.
- Em telas Dolby Vision, o Prisma pode converter metadados RPU de perfil 7 compatível para 8.1 durante a reprodução. A camada de melhoria FEL não é reconstruída.
- Os selos HDR10 e Dolby Vision dependem do HDR ativo no Windows. O selo Atmos fica oculto na saída PCM. No HDMI, a decodificação deve ser confirmada no receptor.

### Áudio e interface

- Melhorias na seleção de áudio para HDMI, fones com áudio espacial e PCM multicanal, com identificação dos canais de saída.
- Novo indicador animado de carregamento de vídeo e áudio, botão de voltar translúcido no canto superior esquerdo e correção do título anterior ao trocar de filme.
- Setas de navegação centralizadas nos botões da tela inicial.

## 0.9.14 · 27 de dezembro de 2026

### Legendas PT-BR e HDR

- Corrigidos cortes no fim das frases e quebras de linha em legendas SRT e WebVTT. Em faixas PT-BR do OpenSubtitles com linhas duplicadas, o Prisma tenta recuperar os espaços usando outra versão compatível, mantendo os tempos originais.
- Em Configurações → Legendas, ajuste o brilho HDR de 203 a 1.000 nits ou escolha SDR. O padrão é 400 nits, limitado pelo pico informado pela tela. Confira o modo ativo em Mais → Diagnóstico.

### Áudio HDMI e reprodução de MKVs

- Inclui as correções das versões locais 0.9.12 e 0.9.13 para identificação e troca de faixas, passthrough HDMI e recuperação quando outro aplicativo ocupa a saída.
- Melhora a leitura de MKVs por HTTPS e mantém a faixa selecionada ao retomar ou avançar quando o servidor permite acesso por posição.

## 0.9.13 · 27 de dezembro de 2026

### Faixas de áudio e navegação em MKVs grandes
- O Prisma lê idiomas, codecs e indicadores de Atmos e DTS-HD MA no começo do MKV mesmo quando o servidor omite o tamanho do arquivo.
- A troca de faixa em uma transmissão sequencial mantém a leitura em andamento. Antes, o pedido de reposicionamento podia interromper o passthrough e provocar uma troca para PCM.
- Ao avançar, voltar ou retomar uma transmissão sequencial, o Prisma verifica novamente se o servidor já aceita leitura por posição. Se aceitar, o filme reabre no ponto escolhido com a seleção de áudio preservada. Caso contrário, a reprodução continua e a barra informa a limitação.

## 0.9.12 · 27 de dezembro de 2026

### Reprodução por Explorar e Recentes
- Em MKVs por HTTPS com suporte a leitura por intervalos, vídeo e áudio compartilham os dados em memória. O Prisma pode consultar o índice no fim do arquivo sem ler todo o filme em sequência.
- O modo de compatibilidade do libmpv passou a respeitar a preferência de passthrough HDMI, o dispositivo escolhido, o volume e a velocidade. A indicação de saída usa o formato informado pelo libmpv.
- Os dois motores usam os mesmos nomes, números e critérios de seleção inicial quando leem as faixas do mesmo MKV pelo leitor compartilhado.
- Quando outro aplicativo bloqueia a saída HDMI, o Prisma tenta reabrir a sessão uma vez e avisa se o dispositivo continua ocupado. Isso evita trocar de faixa por engano.

## 0.9.11 · 27 de dezembro de 2026

### Reprodução HDR10
- Ao abrir um vídeo Dolby Vision 8.1, o Prisma usa a camada HDR10 se a tela anunciar HDR10 sem Dolby Vision.
- Corrigida a seleção de Dolby Vision na Samsung SAM721B quando a conexão anuncia suporte indevido.
- Em Mais → Diagnóstico, confira se aparece “Base HDR10 solicitada”. Mantenha o HDR ligado no Windows e reabra o vídeo após trocar de tela.

## 0.9.10 · 26 de dezembro de 2026

### Legendas
- Em Configurações → Legendas, escolha a cor, o tamanho e o peso do texto. Remova o fundo preto e ative contorno ou sombra.
- Confira a prévia antes de abrir o vídeo. O Prisma salva as preferências automaticamente e permite restaurar o padrão.
- A fonte das legendas agora é independente da barra de reprodução, evitando erros ao abrir vídeos.

## 0.9.9 · 26 de dezembro de 2026

### Áudio e HDMI

- Corrigida a perda de som ao trocar de faixa em filmes pela rede, inclusive ao voltar à faixa inicial.
- O Prisma reaproveita a conexão quando possível e espera até 20 segundos pela nova faixa antes de retomar o vídeo. Se a reprodução já estava pausada, ela permanece assim.
- Uma falha de passthrough em uma faixa não impede que o Prisma tente novamente ao escolher outra. A recuperação de uma saída ocupada continua usando PCM compartilhado.
- A sincronização agora aguarda a conclusão da busca de áudio para evitar buscas repetidas durante o carregamento.

### Reprodução e interface

- Se o Media Foundation retornar `C00D36E6`, o Prisma tenta abrir o vídeo e o áudio com libmpv. Esse modo de compatibilidade usa PCM.
- Os títulos recentes mostram uma barra de progresso e o percentual assistido ao passar o mouse sobre a capa.

### Verificação

- Troca de faixas por HDMI na Samsung HW-Q990F, na sequência DTS-HD MA → Dolby Digital Plus → Dolby Digital → DTS-HD MA, com som e identificação dos formatos no visor.
- Testes de troca rápida, seleção durante a pausa e navegação pela linha do tempo com atraso de rede simulado.
