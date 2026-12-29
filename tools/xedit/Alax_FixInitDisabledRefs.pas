{
  Alax_FixInitDisabledRefs

  Usage: select one plugin in the left pane, right-click > Apply Script.

  For every "Initially Disabled" placed reference of the selected plugin:
    - Z position != -30000                -> set to -30000
    - no Enable Parent (XESP)            -> add XESP = PlayerRef, "Opposite of Parent"

  Skipped on purpose (same rules as the DisabledReferenceIntegrityFix SKSE plugin):
    - actors (ACHR), deleted refs, persistent refs, refs with a Linked Ref (XLKR)
    - refs whose base object is a marker
    - refs that are NEW in this plugin (not an override): an author-disabled ref
      with no enable parent is normally switched on later by a quest/script;
      pinning it to the player would strand it for good (see ONLY_OVERRIDES)
    - refs that are already initially disabled in the plugin that defines them:
      same reason, the override only carries the flag along
    - refs that already have an enable parent other than PlayerRef/opposite:
      intentional setup, never replaced (logged)

  Pass 1 collects and reports. You are then asked before anything is modified.
}
unit UserScript;

const
  Z_FLOOR          = -30000.0;
  Z_EPSILON        = 0.01;
  PLAYER_REF       = '00000014';
  ONLY_OVERRIDES   = True;   // False = also fix refs introduced by the plugin itself
  SKIP_PERSISTENT  = True;
  SKIP_LINKED      = True;

var
  candidates: TList;
  needZ, needXESP: TStringList;
  skippedOtherParent, skippedPlayerNotOpposite, skippedNotEditable: integer;
  checkedCount: integer;

function Initialize: integer;
begin
  Result := 0;
  candidates := TList.Create;
  needZ := TStringList.Create;
  needXESP := TStringList.Create;
  skippedOtherParent := 0;
  skippedPlayerNotOpposite := 0;
  skippedNotEditable := 0;
  checkedCount := 0;
end;

function IsPlacedObject(sig: string): boolean;
begin
  Result := (sig = 'REFR') or (sig = 'PGRE') or (sig = 'PMIS') or (sig = 'PARW') or
            (sig = 'PBAR') or (sig = 'PBEA') or (sig = 'PCON') or (sig = 'PFLA') or
            (sig = 'PHZD');
end;

function IsMarkerBase(e: IInterface): boolean;
var
  base: IInterface;
begin
  Result := False;
  base := BaseRecord(e);
  if not Assigned(base) then
    Exit;
  Result := GetElementNativeValues(base, 'Record Header\Record Flags\Is Marker') <> 0;
end;

// 0 = no XESP, 1 = PlayerRef + opposite (OK), 2 = PlayerRef without opposite, 3 = other parent
function EnableParentState(e: IInterface): integer;
var
  xesp, parent: IInterface;
begin
  xesp := ElementBySignature(e, 'XESP');
  if not Assigned(xesp) then begin
    Result := 0;
    Exit;
  end;
  parent := LinksTo(ElementByPath(xesp, 'Reference'));
  if Assigned(parent) and (GetLoadOrderFormID(parent) = $14) then begin
    if (GetElementNativeValues(xesp, 'Flags') and 1) <> 0 then
      Result := 1
    else
      Result := 2;
  end else
    Result := 3;
end;

function Process(e: IInterface): integer;
var
  z: double;
  state: integer;
  zBad, xespBad: boolean;
begin
  Result := 0;

  if not IsPlacedObject(Signature(e)) then Exit;
  if not GetIsInitiallyDisabled(e) then Exit;
  if GetIsDeleted(e) then Exit;
  if SKIP_PERSISTENT and GetIsPersistent(e) then Exit;
  if ONLY_OVERRIDES and GetIsInitiallyDisabled(MasterOrSelf(e)) then Exit;
  if SKIP_LINKED and ElementExists(e, 'XLKR') then Exit;
  if IsMarkerBase(e) then Exit;

  Inc(checkedCount);

  state := EnableParentState(e);
  if state = 3 then begin
    Inc(skippedOtherParent);
    AddMessage('[skip] other enable parent: ' + Name(e));
    Exit;
  end;
  if state = 2 then begin
    Inc(skippedPlayerNotOpposite);
    AddMessage('[skip] PlayerRef parent WITHOUT opposite flag (ref is enabled in game): ' + Name(e));
    Exit;
  end;

  z := GetElementNativeValues(e, 'DATA\Position\Z');
  zBad := Abs(z - Z_FLOOR) > Z_EPSILON;
  xespBad := state = 0;

  if not (zBad or xespBad) then Exit;

  if not IsEditable(e) then begin
    Inc(skippedNotEditable);
    AddMessage('[skip] not editable: ' + Name(e));
    Exit;
  end;

  candidates.Add(e);
  if zBad then needZ.Add(Name(e) + '  Z=' + FloatToStr(z));
  if xespBad then needXESP.Add(Name(e));
end;

procedure FixRecord(e: IInterface);
var
  z: double;
  xesp: IInterface;
begin
  z := GetElementNativeValues(e, 'DATA\Position\Z');
  if Abs(z - Z_FLOOR) > Z_EPSILON then begin
    SetElementNativeValues(e, 'DATA\Position\Z', Z_FLOOR);
    AddMessage('[fix] Z ' + FloatToStr(z) + ' -> -30000 : ' + Name(e));
  end;

  if not Assigned(ElementBySignature(e, 'XESP')) then begin
    AddMasterIfMissing(GetFile(e), 'Skyrim.esm');
    xesp := Add(e, 'XESP', True);
    SetElementEditValues(xesp, 'Reference', PLAYER_REF);
    SetElementNativeValues(xesp, 'Flags', GetElementNativeValues(xesp, 'Flags') or 1);
    AddMessage('[fix] XESP PlayerRef (opposite) added : ' + Name(e));
  end;
end;

function Finalize: integer;
var
  i: integer;
begin
  Result := 0;

  AddMessage('');
  AddMessage('=== Alax_FixInitDisabledRefs ===');
  AddMessage('Initially disabled refs checked : ' + IntToStr(checkedCount));
  AddMessage('Need Z fix                      : ' + IntToStr(needZ.Count));
  AddMessage('Need XESP PlayerRef/opposite    : ' + IntToStr(needXESP.Count));
  AddMessage('Skipped (other enable parent)   : ' + IntToStr(skippedOtherParent));
  AddMessage('Skipped (PlayerRef, not opposite): ' + IntToStr(skippedPlayerNotOpposite));
  AddMessage('Skipped (not editable)          : ' + IntToStr(skippedNotEditable));

  if candidates.Count = 0 then begin
    AddMessage('Nothing to fix.');
  end else if MessageDlg(IntToStr(candidates.Count) + ' record(s) to fix in place ' +
      '(Z: ' + IntToStr(needZ.Count) + ', XESP: ' + IntToStr(needXESP.Count) + ').' + #13#10 +
      'Apply the fixes now?', mtConfirmation, [mbYes, mbNo], 0) = mrYes then begin
    for i := 0 to candidates.Count - 1 do
      FixRecord(ObjectToElement(candidates[i]));
    AddMessage('Done: ' + IntToStr(candidates.Count) + ' record(s) fixed. Save the plugin to keep the changes.');
  end else
    AddMessage('Report only, nothing modified.');

  candidates.Free;
  needZ.Free;
  needXESP.Free;
end;

end.
