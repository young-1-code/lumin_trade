import { useCallback, useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import { Button, message } from 'antd';
import { api } from '../api';
import { ApiError } from '../api/client';
import { useT0Instances } from '../api/hooks';
import T0Drawer from '../features/t0/T0Drawer';
import T0Grid from '../features/t0/T0Grid';
import { describeError } from '../shared/errors';
import { allowedT0Actions } from '../features/parent-order/stateMachine';
import type { T0Action, T0Instance } from '../shared/types';

const T0_ACTION_TEXT: Record<T0Action, string> = {
  start: '启动',
  pause: '暂停',
  resume: '继续',
  stop: '终止',
};
const BATCH_ACTIONS: T0Action[] = ['start', 'pause', 'resume', 'stop'];

export default function T0Page() {
  const queryClient = useQueryClient();
  const { data: instances = [] } = useT0Instances();
  const [detailId, setDetailId] = useState<string | null>(null);
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [batchBusy, setBatchBusy] = useState(false);

  const actionMutation = useMutation({
    mutationFn: ({ instanceId, action }: { instanceId: string; action: T0Action }) =>
      api.instanceAction(instanceId, action),
    onSuccess: () => {
      void queryClient.invalidateQueries({ queryKey: ['t0'] });
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '操作失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const openDetail = useCallback(
    (instance: T0Instance) => setDetailId(instance.instanceId),
    [],
  );
  const selectedInstances = instances.filter((instance) =>
    selectedIds.includes(instance.instanceId),
  );
  const commonActions = BATCH_ACTIONS.filter(
    (action) =>
      selectedInstances.length > 0 &&
      selectedInstances.every((instance) => allowedT0Actions(instance.status).includes(action)),
  );

  const runBatchAction = async (action: T0Action) => {
    const targets = selectedInstances.filter((instance) =>
      allowedT0Actions(instance.status).includes(action),
    );
    if (targets.length === 0) {
      return;
    }
    setBatchBusy(true);
    const results = await Promise.allSettled(
      targets.map((instance) =>
        actionMutation.mutateAsync({ instanceId: instance.instanceId, action }),
      ),
    );
    setBatchBusy(false);
    const failed = results.filter((result) => result.status === 'rejected').length;
    if (failed > 0) {
      void message.warning(`${failed} 个 T0 实例操作失败，请刷新后重试`);
    }
  };

  return (
    <div className="page t0-page">
      <div className="grid-toolbar">
        <div className="grid-toolbar-summary">
          <span className="muted">
            共 {instances.length} 个 T0 实例
            {selectedInstances.length > 0 ? ` · 已选 ${selectedInstances.length} 个` : ''}
          </span>
          <span className="grid-toolbar-hint">点击蓝色实例号查看详情</span>
          <span className="grid-toolbar-hint">勾选后批量操作</span>
        </div>
        <div className="toolbar-actions">
          {BATCH_ACTIONS.map((action) => (
            <Button
              key={action}
              size="small"
              disabled={selectedInstances.length === 0 || !commonActions.includes(action)}
              danger={action === 'stop'}
              type={action === 'start' || action === 'resume' ? 'primary' : 'default'}
              loading={batchBusy}
              onClick={() => void runBatchAction(action)}
            >
              {selectedInstances.length > 1 ? `批量${T0_ACTION_TEXT[action]}` : T0_ACTION_TEXT[action]}
            </Button>
          ))}
          <span className="muted">强平截止 14:50</span>
        </div>
      </div>
      <T0Grid
        instances={instances}
        onInstanceClick={openDetail}
        onSelectionChanged={(rows) =>
          setSelectedIds(rows.map((row) => row.instanceId))
        }
      />

      <T0Drawer
        instanceId={detailId}
        busy={actionMutation.isPending || batchBusy}
        onClose={() => setDetailId(null)}
        onAction={(instanceId, action) => actionMutation.mutate({ instanceId, action })}
      />
    </div>
  );
}
