#define Version GetStringFileInfo("Nocturne.exe", "ProductVersion")

[Setup]
AppId={{32F95FBE-9046-40EF-83C0-D32B22588D94}
AppName=Nocturne
AppVersion={#Version}
VersionInfoVersion={#Version}.0
DefaultDirName={localappdata}\Programs\Nocturne
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
MinVersion=10.0
DisableProgramGroupPage=yes
WizardStyle=modern dark windows11 hidebevels
WizardSizePercent=130,110
WizardBackColor=#101724
WizardImageFile=assets\twilight.png
WizardSmallImageFile=
DisableWelcomePage=no
DisableDirPage=no
DisableReadyPage=yes
DisableFinishedPage=no
SetupIconFile=assets\frames.ico
UninstallDisplayIcon={app}\Nocturne.exe
OutputDir=dist
OutputBaseFilename=Nocturne-Setup-{#Version}-x64
Compression=lzma2
SolidCompression=yes
RestartApplications=no

[Messages]
SelectDirBrowseLabel=Choose where to install Nocturne, then click Install.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "Nocturne.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "assets\Cormorant-OFL.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\Nocturne"; Filename: "{app}\Nocturne.exe"
Name: "{userdesktop}\Nocturne"; Filename: "{app}\Nocturne.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Nocturne.exe"; Description: "{cm:LaunchProgram,Nocturne}"; Flags: postinstall nowait skipifsilent
Filename: "{app}\Nocturne.exe"; Flags: nowait skipifnotsilent; Check: IsAppUpdate

[Code]
const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
var
  Shortcut, CustomFolder: TNewCheckBox;

  LeftEdge, ContentWidth: Integer;
  Artwork: TBitmap;
  DefaultTop, DefaultNext, DefaultCancel, DefaultW, DefaultH, DefaultOuterHeight: Integer;

function IsAppUpdate(): Boolean;
begin
  Result := WizardSilent and (ExpandConstant('{param:NOCTURNEUPDATE|0}') = '1');
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Attempt: Integer;
begin
  Result := '';
  if not IsAppUpdate() then Exit;
  for Attempt := 1 to 100 do begin
    if not CheckForMutexes('Local\Nocturne.SingleInstance') then Exit;
    Sleep(100);
  end;
  Result := 'Nocturne is still running. Close it and try the update again.';
end;

function BitBlt(Dest, X, Y, W, H, Src, SX, SY, Rop: Integer): Boolean;
  external 'BitBlt@gdi32.dll stdcall';

procedure PrepareArtwork();
var
  W, H, Split: Integer;
  Image: TBitmap;
begin
  Image := WizardForm.WizardBitmapImage.Bitmap;
  W := Image.Width;
  H := Image.Height;
  Split := W * 48 div 100;
  Artwork := TBitmap.Create;
  Artwork.Width := W;
  Artwork.Height := H;
  BitBlt(Artwork.Canvas.Handle, 0, 0, Split, H, Image.Canvas.Handle, W - Split, 0, $CC0020);
  Artwork.Canvas.Brush.Color := $00261C14;
  Artwork.Canvas.Pen.Color := Artwork.Canvas.Brush.Color;
  Artwork.Canvas.Rectangle(Split, 0, W, H);
  WizardForm.WizardBitmapImage.Visible := False;
  WizardForm.WizardBitmapImage2.Visible := False;
  LeftEdge := WizardForm.ClientWidth * 48 div 100 + ScaleX(30);
  ContentWidth := WizardForm.ClientWidth - LeftEdge - ScaleX(30);
end;

procedure StylePage(Title, Subtitle: TNewStaticText; const Body: String);
begin
  Title.AutoSize := False;
  Title.SetBounds(LeftEdge, ScaleY(65), ContentWidth, ScaleY(55));
  Title.Font.Name := 'Georgia';
  Title.Font.Size := 32;
  Title.Font.Style := [];
  Title.Caption := 'Nocturne';
  Subtitle.AutoSize := False;
  Subtitle.SetBounds(LeftEdge, ScaleY(120), ContentWidth, ScaleY(60));
  Subtitle.Font.Size := 11;
  Subtitle.Caption := Body;
end;

function OptionBox(const Text: String; Y: Integer): TNewCheckBox;
begin
  Result := TNewCheckBox.Create(WizardForm);
  Result.Parent := WizardForm.WelcomePage;
  Result.SetBounds(LeftEdge, ScaleY(Y), ContentWidth, ScaleY(24));
  Result.Caption := Text;
end;

procedure UpdateAction(Sender: TObject);
begin
  if CustomFolder.Checked then WizardForm.NextButton.Caption := '&Next'
  else WizardForm.NextButton.Caption := '&Install Nocturne';
end;

procedure InitializeWizard();
var
  VersionLabel: TNewStaticText;
begin
  PrepareArtwork();
  DefaultTop := WizardForm.NextButton.Top;
  DefaultNext := WizardForm.NextButton.Left;
  DefaultCancel := WizardForm.CancelButton.Left;
  DefaultW := WizardForm.NextButton.Width;
  DefaultH := WizardForm.NextButton.Height;
  DefaultOuterHeight := WizardForm.OuterNotebook.Height;
  StylePage(WizardForm.WelcomeLabel1, WizardForm.WelcomeLabel2,
    'Turn your videos into live wallpapers.');
  StylePage(WizardForm.FinishedHeadingLabel, WizardForm.FinishedLabel,
    'Installation complete.');
  Shortcut := OptionBox('Create a desktop shortcut', 201);
  Shortcut.Checked := WizardIsTaskSelected('desktopicon');
  CustomFolder := OptionBox('Choose installation folder', 230);
  CustomFolder.OnClick := @UpdateAction;
  VersionLabel := TNewStaticText.Create(WizardForm);
  VersionLabel.Parent := WizardForm.WelcomePage;
  VersionLabel.Caption := 'VERSION {#Version}     /     WINDOWS X64';
  VersionLabel.Left := LeftEdge;
  VersionLabel.Top := ScaleY(40);
  VersionLabel.Font.Size := 8;
  WizardForm.RunList.SetBounds(LeftEdge, ScaleY(200), ContentWidth, ScaleY(50));
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = wpSelectTasks) or
    ((PageID = wpSelectDir) and not CustomFolder.Checked and not WizardSilent);
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = wpWelcome) and not WizardSilent then begin
    if Shortcut.Checked then WizardSelectTasks('desktopicon')
    else WizardSelectTasks('!desktopicon');
  end;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if (CurPageID = wpWelcome) or (CurPageID = wpFinished) then begin
    WizardForm.OuterNotebook.Height := WizardForm.ClientHeight - ScaleY(80);
    WizardSetBackImage([Artwork], True, True, 255);
    WizardForm.NextButton.SetBounds(LeftEdge, WizardForm.ClientHeight - ScaleY(70),
      ContentWidth - ScaleX(88), ScaleY(33));
    WizardForm.CancelButton.SetBounds(LeftEdge + ContentWidth - ScaleX(80),
      WizardForm.NextButton.Top, ScaleX(80), ScaleY(33));
    if CurPageID = wpWelcome then begin
      UpdateAction(nil);
      WizardForm.ActiveControl := WizardForm.NextButton;
    end else WizardForm.NextButton.Width := ContentWidth;
  end else begin
    WizardForm.OuterNotebook.Height := DefaultOuterHeight;
    WizardSetBackImage([], True, True, 255);
    WizardForm.NextButton.SetBounds(DefaultNext, DefaultTop, DefaultW, DefaultH);
    WizardForm.CancelButton.SetBounds(DefaultCancel, DefaultTop, DefaultW, DefaultH);
    if CurPageID = wpSelectDir then begin
      WizardForm.NextButton.Caption := '&Install';
      WizardForm.BackButton.Left := DefaultNext - DefaultW - ScaleX(8);
    end;
  end;
end;

procedure CurStepChanged(Step: TSetupStep);
begin
  if Step = ssPostInstall then
    if RegValueExists(HKCU, RunKey, 'Nocturne') or RegValueExists(HKCU, RunKey, 'Latar') then
      if RegWriteStringValue(HKCU, RunKey, 'Nocturne', ExpandConstant('"{app}\Nocturne.exe" --background')) then
        RegDeleteValue(HKCU, RunKey, 'Latar');
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Command: String;
begin
  if (Step = usUninstall) and RegQueryStringValue(HKCU, RunKey, 'Nocturne', Command) then
    if CompareText(Command, ExpandConstant('"{app}\Nocturne.exe" --background')) = 0 then
      RegDeleteValue(HKCU, RunKey, 'Nocturne');
end;

