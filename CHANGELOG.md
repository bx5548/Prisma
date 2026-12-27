# Histórico de versões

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
