/* =========================================================
   Sistema de Controle de Chamados - Criar o banco completo
   ---------------------------------------------------------
   Executar UMA vez no SQL Server Management Studio (SSMS).
   Cria o banco ControleChamados com todas as tabelas, os
   dados iniciais (perfis, setores, status, prioridades e
   categorias) e o administrador:

       admin@suptecnology.com  /  admin123

   Se o banco já existir, o script avisa e não faz nada.
   ========================================================= */

/* Necessário para o índice filtrado do CPF (no SSMS já vem ligado) */
SET QUOTED_IDENTIFIER ON;
GO

IF DB_ID(N'ControleChamados') IS NOT NULL
BEGIN
    PRINT N'O banco ControleChamados já existe. Nada foi feito.';
    PRINT N'Para limpar os dados, use o 02_limpar_dados_de_teste.sql.';
    SET NOEXEC ON;      /* os próximos comandos não são executados */
END
GO

CREATE DATABASE ControleChamados;
GO

USE ControleChamados;
GO

/* ---------- Tabelas de apoio (cadastros) ---------- */

CREATE TABLE Perfil (
    id_perfil   INT IDENTITY(1,1) NOT NULL,
    nome        NVARCHAR(50)  NOT NULL,
    descricao   NVARCHAR(200) NULL,
    CONSTRAINT PK_Perfil PRIMARY KEY (id_perfil),
    CONSTRAINT UQ_Perfil_nome UNIQUE (nome)
);

CREATE TABLE Setor (
    id_setor    INT IDENTITY(1,1) NOT NULL,
    nome        NVARCHAR(100) NOT NULL,
    CONSTRAINT PK_Setor PRIMARY KEY (id_setor),
    CONSTRAINT UQ_Setor_nome UNIQUE (nome)
);

CREATE TABLE Categoria (
    id_categoria INT IDENTITY(1,1) NOT NULL,
    nome         NVARCHAR(50) NOT NULL,
    CONSTRAINT PK_Categoria PRIMARY KEY (id_categoria),
    CONSTRAINT UQ_Categoria_nome UNIQUE (nome)
);

CREATE TABLE Prioridade (
    id_prioridade INT IDENTITY(1,1) NOT NULL,
    nome          NVARCHAR(30) NOT NULL,
    prazo_horas   INT NOT NULL,
    CONSTRAINT PK_Prioridade PRIMARY KEY (id_prioridade),
    CONSTRAINT UQ_Prioridade_nome UNIQUE (nome),
    CONSTRAINT CK_Prioridade_prazo CHECK (prazo_horas > 0)
);

CREATE TABLE Status (
    id_status   INT IDENTITY(1,1) NOT NULL,
    nome        NVARCHAR(30) NOT NULL,
    CONSTRAINT PK_Status PRIMARY KEY (id_status),
    CONSTRAINT UQ_Status_nome UNIQUE (nome)
);

/* ---------- Usuário ---------- */

CREATE TABLE Usuario (
    id_usuario    INT IDENTITY(1,1) NOT NULL,
    nome          NVARCHAR(100) NOT NULL,
    email         NVARCHAR(150) NOT NULL,
    cpf           CHAR(11)      NULL,          -- só os 11 números
    senha_hash    NVARCHAR(255) NULL,          -- SHA-256 de "email:senha"
    telefone      VARCHAR(20)   NULL,
    ativo         BIT           NOT NULL CONSTRAINT DF_Usuario_ativo DEFAULT (1),
    data_cadastro DATETIME2(0)  NOT NULL CONSTRAINT DF_Usuario_data DEFAULT (SYSDATETIME()),
    id_perfil     INT           NOT NULL,
    id_setor      INT           NOT NULL,
    CONSTRAINT PK_Usuario PRIMARY KEY (id_usuario),
    CONSTRAINT UQ_Usuario_email UNIQUE (email),
    CONSTRAINT CK_Usuario_cpf CHECK (cpf IS NULL OR (LEN(cpf) = 11 AND cpf NOT LIKE '%[^0-9]%')),
    CONSTRAINT FK_Usuario_Perfil FOREIGN KEY (id_perfil) REFERENCES Perfil (id_perfil),
    CONSTRAINT FK_Usuario_Setor  FOREIGN KEY (id_setor)  REFERENCES Setor (id_setor)
);

/* ---------- Chamado ---------- */

CREATE TABLE Chamado (
    id_chamado       INT IDENTITY(1,1) NOT NULL,
    titulo           NVARCHAR(150)  NOT NULL,
    descricao        NVARCHAR(MAX)  NOT NULL,
    data_abertura    DATETIME2(0)   NOT NULL CONSTRAINT DF_Chamado_abertura DEFAULT (SYSDATETIME()),
    data_fechamento  DATETIME2(0)   NULL,
    solucao          NVARCHAR(MAX)  NULL,      -- o que o técnico fez, preenchido ao fechar
    id_solicitante   INT NOT NULL,
    id_tecnico       INT NULL,                 -- NULL enquanto nenhum técnico assumiu
    id_categoria     INT NULL,
    id_prioridade    INT NOT NULL CONSTRAINT DF_Chamado_prioridade DEFAULT (2),   -- Média
    id_status        INT NOT NULL CONSTRAINT DF_Chamado_status     DEFAULT (1),   -- Aberto
    id_setor_destino INT NULL,                 -- setor para onde o chamado foi enviado
    CONSTRAINT PK_Chamado PRIMARY KEY (id_chamado),
    CONSTRAINT FK_Chamado_Solicitante  FOREIGN KEY (id_solicitante)   REFERENCES Usuario (id_usuario),
    CONSTRAINT FK_Chamado_Tecnico      FOREIGN KEY (id_tecnico)       REFERENCES Usuario (id_usuario),
    CONSTRAINT FK_Chamado_Categoria    FOREIGN KEY (id_categoria)     REFERENCES Categoria (id_categoria),
    CONSTRAINT FK_Chamado_Prioridade   FOREIGN KEY (id_prioridade)    REFERENCES Prioridade (id_prioridade),
    CONSTRAINT FK_Chamado_Status       FOREIGN KEY (id_status)        REFERENCES Status (id_status),
    CONSTRAINT FK_Chamado_SetorDestino FOREIGN KEY (id_setor_destino) REFERENCES Setor (id_setor),
    CONSTRAINT CK_Chamado_datas CHECK (data_fechamento IS NULL OR data_fechamento >= data_abertura)
);

/* ---------- Interação (histórico - reservada para uso futuro) ---------- */

CREATE TABLE Interacao (
    id_interacao INT IDENTITY(1,1) NOT NULL,
    mensagem     NVARCHAR(MAX) NOT NULL,
    data_hora    DATETIME2(0)  NOT NULL CONSTRAINT DF_Interacao_data DEFAULT (SYSDATETIME()),
    id_chamado   INT NOT NULL,
    id_usuario   INT NOT NULL,
    CONSTRAINT PK_Interacao PRIMARY KEY (id_interacao),
    CONSTRAINT FK_Interacao_Chamado FOREIGN KEY (id_chamado) REFERENCES Chamado (id_chamado),
    CONSTRAINT FK_Interacao_Usuario FOREIGN KEY (id_usuario) REFERENCES Usuario (id_usuario)
);
GO

/* ---------- Índices ---------- */

/* CPF único, mas permite vários usuários sem CPF (NULL) */
CREATE UNIQUE INDEX UQ_Usuario_cpf ON Usuario (cpf) WHERE cpf IS NOT NULL;

CREATE INDEX IX_Chamado_Solicitante  ON Chamado (id_solicitante);
CREATE INDEX IX_Chamado_Tecnico      ON Chamado (id_tecnico);
CREATE INDEX IX_Chamado_Status       ON Chamado (id_status);
CREATE INDEX IX_Chamado_SetorDestino ON Chamado (id_setor_destino);
CREATE INDEX IX_Interacao_Chamado    ON Interacao (id_chamado);
GO

/* ---------- Dados iniciais ----------
   O programa em C usa os ids 1, 2 e 3 de Perfil e os ids
   1 (Aberto) e 5 (Fechado) de Status: não altere a ordem. */

INSERT INTO Perfil (nome, descricao) VALUES
    (N'Administrador', N'Gerencia usuários, cadastros e configurações'),
    (N'Técnico',       N'Atende e resolve chamados'),
    (N'Cliente',       N'Abre e consulta apenas os próprios chamados');

INSERT INTO Setor (nome) VALUES
    (N'TI'), (N'Financeiro'), (N'RH'), (N'Comercial'), (N'Compras');

INSERT INTO Status (nome) VALUES
    (N'Aberto'), (N'Em atendimento'), (N'Aguardando'), (N'Resolvido'), (N'Fechado');

INSERT INTO Prioridade (nome, prazo_horas) VALUES
    (N'Baixa', 72), (N'Média', 24), (N'Alta', 8), (N'Urgente', 2);

INSERT INTO Categoria (nome) VALUES
    (N'Hardware'), (N'Software'), (N'Rede'), (N'Acesso');

/* Administrador inicial. A senha é guardada como SHA-256 de
   "email:senha", a mesma fórmula usada pelo programa em C. */
INSERT INTO Usuario (nome, email, senha_hash, id_perfil, id_setor)
VALUES (N'Administrador',
        N'admin@suptecnology.com',
        CONVERT(NVARCHAR(255),
                HASHBYTES('SHA2_256',
                          CONCAT(LOWER(N'admin@suptecnology.com'), N':',
                                 CONVERT(NVARCHAR(100), N'admin123'))), 2),
        1,      -- Administrador
        1);     -- TI
GO

/* Conferência */
SELECT u.id_usuario, u.nome, u.email, p.nome AS perfil, s.nome AS setor
FROM Usuario u
JOIN Perfil p ON p.id_perfil = u.id_perfil
JOIN Setor  s ON s.id_setor  = u.id_setor;
GO

SET NOEXEC OFF;
GO
